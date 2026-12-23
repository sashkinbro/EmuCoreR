// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
//
// What happens to an achievement that is unlocked without a connection. rcheevos runs here with a server of our own:
//   paused       the game waits in its menu until the connection is back, and is closed after that
//   closed       the game is closed while there is no connection
//   gave up      the client says that the error is final, as EmuCoreR did for every error before
// The unlock is the last one of the game, so its mastery is still to be shown when the game is unloaded.

#include "rc_client.h"

#include <stdio.h>
#include <string.h>

static uint8_t g_memory[256];
static rc_clock_t g_now = 1000;
static int g_offline_status;  // 0 with a connection
static int g_sent, g_unlocked, g_errors, g_mastered;

static uint32_t ReadMemory(uint32_t address, uint8_t* buffer, uint32_t size, rc_client_t* client)
{
  (void)client;
  if (address + size > sizeof(g_memory))
    return 0;
  memcpy(buffer, g_memory + address, size);
  return size;
}

static rc_clock_t Now(const rc_client_t* client)
{
  (void)client;
  return g_now;
}

static const char* Answer(const char* request)
{
  if (strstr(request, "r=login2"))
  {
    return "{\"Success\":true,\"User\":\"u\",\"AccountType\":\"\",\"Token\":\"t\",\"Score\":1,\"SoftcoreScore\":1,"
           "\"Messages\":0,\"Permissions\":1}";
  }
  if (strstr(request, "r=achievementsets"))
  {
    return "{\"Success\":true,\"GameId\":7,\"Title\":\"G\",\"ConsoleId\":12,\"ImageIconUrl\":\"http://x/a.png\","
           "\"RichPresenceGameId\":7,\"RichPresencePatch\":\"\",\"Sets\":[{\"AchievementSetId\":1,\"GameId\":7,"
           "\"Title\":null,\"Type\":\"core\",\"ImageIconUrl\":\"http://x/a.png\",\"Achievements\":[{\"ID\":55,"
           "\"Title\":\"A\",\"Description\":\"D\",\"Flags\":3,\"Points\":5,\"MemAddr\":\"0xH0001=1\",\"Author\":\"a\","
           "\"BadgeName\":\"1\",\"Created\":1,\"Modified\":1}],\"Leaderboards\":[]}]}";
  }
  if (strstr(request, "r=awardachievement"))
  {
    g_unlocked++;
    return "{\"Success\":true,\"Score\":6,\"SoftcoreScore\":1,\"AchievementID\":55,\"AchievementsRemaining\":0}";
  }
  return "{\"Success\":true}";
}

static void ServerCall(const rc_api_request_t* request, rc_client_server_callback_t callback, void* data,
                       rc_client_t* client)
{
  (void)client;
  const char* const text = request->post_data ? request->post_data : "";
  if (strstr(text, "r=awardachievement"))
    g_sent++;

  rc_api_server_response_t response;
  memset(&response, 0, sizeof(response));
  response.http_status_code = g_offline_status ? g_offline_status : 200;
  response.body = g_offline_status ? "" : Answer(text);
  response.body_length = strlen(response.body);
  callback(&response, data);
}

static void OnEvent(const rc_client_event_t* event, rc_client_t* client)
{
  (void)client;
  g_errors += event->type == RC_CLIENT_EVENT_SERVER_ERROR;
  g_mastered += event->type == RC_CLIENT_EVENT_GAME_COMPLETED;
}

static void OnDone(int result, const char* error, rc_client_t* client, void* what)
{
  (void)client;
  if (result != RC_OK)
    printf("%s failed: %d %s\n", (const char*)what, result, error ? error : "");
}

static int Run(const char* name, int offline_status, int close_offline, int expected_unlocks)
{
  memset(g_memory, 0, sizeof(g_memory));
  g_offline_status = g_sent = g_unlocked = g_errors = g_mastered = 0;

  rc_client_t* const client = rc_client_create(ReadMemory, ServerCall);
  rc_client_set_event_handler(client, OnEvent);
  rc_client_set_get_time_millisecs_function(client, Now);
  rc_client_begin_login_with_token(client, "u", "t", OnDone, "login");
  rc_client_begin_load_game(client, "0123456789abcdef0123456789abcdef", OnDone, "load");
  for (int i = 0; i < 5; i++, g_now += 17)
    rc_client_do_frame(client);

  g_offline_status = offline_status;
  g_memory[1] = 1;
  for (int i = 0; i < 5; i++, g_now += 17)
    rc_client_do_frame(client);
  if (close_offline)
    rc_client_unload_game(client);
  for (int i = 0; i < 40; i++, g_now += 250)
    rc_client_idle(client);
  const int sent_offline = g_sent;

  g_offline_status = 0;
  for (int i = 0; i < 180; i++, g_now += 1000)
    rc_client_idle(client);
  if (!close_offline)
    rc_client_unload_game(client);
  rc_client_destroy(client);

  const int ok = g_unlocked == expected_unlocks && g_errors == !expected_unlocks &&
                 g_mastered == (expected_unlocks && !close_offline);
  printf("%s %-8s sent %d times offline, unlocked %d, errors %d, mastery shown %d\n", ok ? "PASS" : "FAIL", name,
         sent_offline, g_unlocked, g_errors, g_mastered);
  return !ok;
}

int main(void)
{
  setvbuf(stdout, NULL, _IONBF, 0);
  int failures = Run("paused", RC_API_SERVER_RESPONSE_RETRYABLE_CLIENT_ERROR, 0, 1);
  failures += Run("closed", RC_API_SERVER_RESPONSE_RETRYABLE_CLIENT_ERROR, 1, 1);
  failures += Run("gave up", RC_API_SERVER_RESPONSE_CLIENT_ERROR, 0, 0);
  printf("Achievements Oracle Summary: 3 targets, %d failures\n", failures);
  return failures != 0;
}
