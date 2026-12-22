#include "core/cdrom/cdrom_async_reader.h"
#include "common/util/log.h"
#include <pthread.h>
Log_SetChannel(CDROMAsyncReader);

CDROMAsyncReader::CDROMAsyncReader() = default;

CDROMAsyncReader::~CDROMAsyncReader()
{
  StopThread();
}

void CDROMAsyncReader::StartThread(uint32_t readahead_count)
{
  if (IsUsingThread())
    StopThread();

  m_buffers.clear();
  m_buffers.resize(readahead_count);
  EmptyBuffers();

  m_shutdown_flag.store(false);
  m_read_thread = std::thread(&CDROMAsyncReader::WorkerThreadEntryPoint, this);
  Log_InfoPrintf("Read thread started with readahead of %u sectors", readahead_count);
}

void CDROMAsyncReader::StopThread()
{
  if (!IsUsingThread())
    return;

  {
    std::unique_lock<std::mutex> lock(m_mutex);
    m_shutdown_flag.store(true);
    m_next_position_set.store(false);
    m_can_readahead.store(false);
    m_do_read_cv.notify_one();
  }

  m_read_thread.join();
  EmptyBuffers();
  m_buffers.clear();
}

void CDROMAsyncReader::SetMedia(std::unique_ptr<CDImage> media)
{
  if (IsUsingThread())
  {
    std::unique_lock<std::mutex> lock(m_mutex);
    m_next_position_set.store(false);
    m_can_readahead.store(false);
    m_notify_read_complete_cv.wait(lock, [this]() { return !m_is_reading.load(); });
    m_next_position_set.store(false);
    m_can_readahead.store(false);
    EmptyBuffers();
    m_media = std::move(media);
    return;
  }

  m_media = std::move(media);
}

std::unique_ptr<CDImage> CDROMAsyncReader::RemoveMedia()
{
  if (IsUsingThread())
  {
    std::unique_lock<std::mutex> lock(m_mutex);
    m_next_position_set.store(false);
    m_can_readahead.store(false);
    m_notify_read_complete_cv.wait(lock, [this]() { return !m_is_reading.load(); });
    m_next_position_set.store(false);
    m_can_readahead.store(false);
    EmptyBuffers();
    return std::move(m_media);
  }

  return std::move(m_media);
}

void CDROMAsyncReader::QueueReadSector(CDImage::LBA lba)
{
  if (!IsUsingThread())
  {
    ReadSectorNonThreaded(lba);
    return;
  }

  // What is buffered is thrown away when the thread gets to a request it has not seen yet, so then it is of no use.
  const uint32_t buffer_count = m_next_position_set.load() ? 0 : m_buffer_count.load();
  if (buffer_count > 0)
  {
    // don't re-read the same sector if it was the last one we read
    // the CDC code does this when seeking->reading
    const uint32_t buffer_front = m_buffer_front.load();
    if (m_buffers[buffer_front].lba == lba && m_buffers[buffer_front].result)
      return;

    // did we readahead to the correct sector? Games skip some, too.
    for (uint32_t i = 1; i < buffer_count; i++)
    {
      const uint32_t buffer = (buffer_front + i) % static_cast<uint32_t>(m_buffers.size());
      if (m_buffers[buffer].lba != lba || !m_buffers[buffer].result)
        continue;

      // great, don't need a seek, but still kick the thread to start reading ahead again
      m_buffer_front.store(buffer);
      m_buffer_count.fetch_sub(i);
      m_can_readahead.store(true);
      m_do_read_cv.notify_one();
      return;
    }
  }

  // we need to toss away our readahead and start fresh
  std::unique_lock<std::mutex> lock(m_mutex);
  m_next_position_set.store(true);
  m_next_position = lba;
  m_do_read_cv.notify_one();
}

bool CDROMAsyncReader::ReadSectorUncached(CDImage::LBA lba, CDImage::SubChannelQ* subq, SectorBuffer* data)
{
  if (!IsUsingThread())
    return InternalReadSectorUncached(lba, subq, data);

  std::unique_lock lock(m_mutex);

  // wait until the read thread is done with its current sector, not with everything it reads ahead
  m_uncached_read_waiting = true;
  m_notify_read_complete_cv.wait(lock, [this]() { return !m_is_reading.load(); });

  // read while the lock is held so it has to wait
  const CDImage::LBA prev_lba = m_media->GetPositionOnDisc();
  const bool result = InternalReadSectorUncached(lba, subq, data);
  if (!m_media->Seek(prev_lba))
  {
    Log_ErrorPrintf("Failed to re-seek to cached position %u", prev_lba);
    m_can_readahead.store(false);
  }

  m_uncached_read_waiting = false;
  m_notify_read_complete_cv.notify_all();
  return result;
}

bool CDROMAsyncReader::InternalReadSectorUncached(CDImage::LBA lba, CDImage::SubChannelQ* subq, SectorBuffer* data)
{
  if (m_media->GetPositionOnDisc() != lba && !m_media->Seek(lba))
  {
    Log_WarningPrintf("Seek to LBA %u failed", lba);
    return false;
  }

  if (!m_media->ReadRawSector(data, subq))
  {
    Log_WarningPrintf("Read of LBA %u failed", lba);
    return false;
  }

  return true;
}

bool CDROMAsyncReader::WaitForReadToComplete()
{
  // Safe without locking with memory_order_seq_cst.
  if (!m_next_position_set.load() && m_buffer_count.load() > 0)
    return m_buffers[m_buffer_front.load()].result;

  std::unique_lock<std::mutex> lock(m_mutex);
  m_notify_read_complete_cv.wait(
    lock, [this]() { return (m_buffer_count.load() > 0 || m_seek_error.load()) && !m_next_position_set.load(); });
  if (m_seek_error.load())
    return false; // until the next request, there will be nothing else to wait for

  const uint32_t front = m_buffer_front.load();
  return m_buffers[front].result;
}

void CDROMAsyncReader::EmptyBuffers()
{
  m_buffer_front.store(0);
  m_buffer_back.store(0);
  m_buffer_count.store(0);
}

bool CDROMAsyncReader::ReadSectorIntoBuffer(std::unique_lock<std::mutex>& lock)
{
  if (!m_media || m_shutdown_flag.load())
    return false;

  const uint32_t slot = m_buffer_back.load();
  m_buffer_back.store((slot + 1) % static_cast<uint32_t>(m_buffers.size()));

  BufferSlot& buffer = m_buffers[slot];
  buffer.lba = m_media->GetPositionOnDisc();
  m_is_reading.store(true);
  lock.unlock();

  buffer.result = m_media->ReadRawSector(buffer.data.data(), &buffer.subq);

  lock.lock();
  m_is_reading.store(false);
  m_buffer_count.fetch_add(1);
  m_notify_read_complete_cv.notify_all();
  return true;
}

void CDROMAsyncReader::ReadSectorNonThreaded(CDImage::LBA lba)
{
  m_buffers.resize(1);
  m_seek_error.store(false);
  EmptyBuffers();

  if (m_media->GetPositionOnDisc() != lba && !m_media->Seek(lba))
  {
    Log_WarningPrintf("Seek to LBA %u failed", lba);
    m_seek_error.store(true);
    return;
  }

  BufferSlot& buffer = m_buffers.front();
  buffer.lba = m_media->GetPositionOnDisc();

  buffer.result = m_media->ReadRawSector(buffer.data.data(), &buffer.subq);
  m_buffer_count.fetch_add(1);
}

void CDROMAsyncReader::WorkerThreadEntryPoint()
{
  pthread_setname_np(pthread_self(), "EmuCoreR-CD");

  std::unique_lock lock(m_mutex);

  for (;;)
  {
    m_do_read_cv.wait(
      lock, [this]() { return (m_shutdown_flag.load() || m_next_position_set.load() || m_can_readahead.load()); });
    if (m_shutdown_flag.load())
      break;

    if (!m_media)
    {
      m_next_position_set.store(false);
      m_can_readahead.store(false);
      continue;
    }

    for (;;)
    {
      if (m_next_position_set.load())
      {
        if (!m_media || m_shutdown_flag.load())
        {
          m_next_position_set.store(false);
          m_can_readahead.store(false);
          break;
        }

        // discard buffers, we're seeking to a new location
        const CDImage::LBA seek_location = m_next_position.load();
        EmptyBuffers();
        m_next_position_set.store(false);
        m_seek_error.store(false);
        m_is_reading.store(true);
        lock.unlock();

        // seek without lock held in case it takes time
        const bool seek_result = (m_media->GetPositionOnDisc() == seek_location || m_media->Seek(seek_location));

        lock.lock();
        m_is_reading.store(false);
        m_notify_read_complete_cv.notify_all();

        if (m_shutdown_flag.load() || !m_media)
        {
          m_next_position_set.store(false);
          m_can_readahead.store(false);
          break;
        }

        // did another request come in? abort if so
        if (m_next_position_set.load())
          continue;

        // did we fail the seek?
        if (!seek_result)
        {
          // add the error result, and don't try to read ahead
          Log_WarningPrintf("Seek to LBA %u failed", seek_location);
          m_seek_error.store(true);
          m_can_readahead.store(false);
          m_notify_read_complete_cv.notify_all();
          break;
        }

        // go go read ahead!
        m_can_readahead.store(true);
      }

      if (!m_can_readahead.load() || !m_media || m_shutdown_flag.load())
        break;

      // readahead time! read as many sectors as we have space for
      while (m_buffer_count.load() < static_cast<uint32_t>(m_buffers.size()))
      {
        m_notify_read_complete_cv.wait(lock, [this]() { return !m_uncached_read_waiting; });
        if (m_shutdown_flag.load() || !m_can_readahead.load() || !m_media || m_next_position_set.load())
        {
          // a seek request, media change, or shutdown came in while we were reading
          break;
        }

        // stop reading if we hit the end or get an error
        if (!ReadSectorIntoBuffer(lock))
          break;
      }

      // readahead buffer is full or errored at this point
      m_can_readahead.store(false);
      m_notify_read_complete_cv.notify_all();
      break;
    }
  }
}
