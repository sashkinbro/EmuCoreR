// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.common.helppreview

import com.sbro.emucorer.R

/**
 * Previews for the PlayStation core options (their localized descriptions are the help texts) and for the
 * app options that only EmuCoreR has. Drawers live in the Ps1Previews* files.
 */
internal val ps1Previews: List<Pair<Int, CustomPreview>> by lazy {
    val cropMode = CustomPreview(
        gfxDisplayCrop, usesScene = true,
        labels = R.string.ecr_core_choice_none to R.string.ecr_core_choice_only_overscan_area
    )
    listOf(
        // Console and disc.
        R.string.ecr_core_console_region_desc to consoleRegionPreview,
        R.string.ecr_core_cdrom_regioncheck_desc to regionCheckPreview,
        R.string.ecr_core_cdrom_readthread_desc to ps1ReadThreadPreview.labeled(HELP_OFF_ON),
        R.string.ecr_core_cdrom_loadimagepatches_desc to imagePatchesPreview,
        R.string.ecr_core_cdrom_loadimagetoram_desc to preloadPreview(compressed = false),
        R.string.ecr_core_cdrom_precachechd_desc to preloadPreview(compressed = true),
        R.string.ecr_core_cdrom_autodiscchange_desc to autoDiscChangePreview,
        R.string.ecr_core_main_rewind_desc to rewindPreview,
        R.string.ecr_core_cdrom_fastloading_desc to fastLoadingPreview,
        R.string.ecr_core_cdrom_readspeedup_desc to readSpeedupPreview,
        R.string.ecr_core_cdrom_seekspeedup_desc to seekSpeedupPreview,
        R.string.ecr_core_cdrom_readaheadsectors_desc to readaheadPreview,
        R.string.ecr_core_cpu_executionmode_desc to cpuModePreview,
        // Renderer and display.
        R.string.ecr_core_gpu_usesoftwarerendererforreadbacks_desc to readbacksPreview,
        R.string.ecr_core_gpu_ditheringmode_desc to ditheringPreview,
        R.string.ecr_core_gpu_forcentsctimings_desc to forceNtscPreview,
        R.string.ecr_core_display_force4_3for24bit_desc to force43For24BitPreview,
        R.string.ecr_core_gpu_chromasmoothing24bit_desc to chromaSmoothingPreview,
        R.string.ecr_core_gpu_downsamplemode_desc to downsamplePreview,
        R.string.ecr_core_display_cropmode_desc to cropMode,
        R.string.ecr_core_display_activestartoffset_desc to offsetPreview(edge = 0, crop = true),
        R.string.ecr_core_display_activeendoffset_desc to offsetPreview(edge = 1, crop = false),
        R.string.ecr_core_display_linestartoffset_desc to offsetPreview(edge = 2, crop = true),
        R.string.ecr_core_display_lineendoffset_desc to offsetPreview(edge = 3, crop = false),
        // Geometry correction.
        R.string.ecr_core_gpu_pgxpenable_desc to pgxpEnablePreview,
        R.string.ecr_core_gpu_pgxpculling_desc to pgxpCullingPreview,
        R.string.ecr_core_gpu_pgxptexturecorrection_desc to pgxpTexturePreview,
        R.string.ecr_core_gpu_pgxpcolorcorrection_desc to pgxpColorPreview,
        R.string.ecr_core_gpu_pgxpdepthbuffer_desc to pgxpDepthBufferPreview,
        R.string.ecr_core_gpu_pgxptransparentdepthtest_desc to pgxpTransparentDepthPreview,
        R.string.ecr_core_gpu_pgxpdisableon2dpolygons_desc to pgxp2dPreview,
        R.string.ecr_core_gpu_pgxpvertexcache_desc to pgxpVertexCachePreview,
        R.string.ecr_core_gpu_pgxpcpu_desc to pgxpCpuPreview,
        R.string.ecr_core_gpu_pgxppreserveprojfp_desc to pgxpPreserveProjPreview,
        R.string.ecr_core_gpu_pgxptolerance_desc to pgxpTolerancePreview,
        R.string.ecr_core_gpu_pgxpdepthclearthreshold_desc to pgxpDepthClearPreview,
        // Controllers.
        R.string.ecr_core_controller_analogcombo_desc to analogComboPreview,
        R.string.ecr_core_controller_showcrosshair_desc to crosshairPreview,
        R.string.ecr_core_controller1_forceanalog_desc to forceAnalogPreview,
        R.string.ecr_core_controller2_forceanalog_desc to forceAnalogPreview,
        R.string.ecr_core_controller1_analogdpadindigitalmode_desc to analogDpadPreview,
        R.string.ecr_core_controller2_analogdpadindigitalmode_desc to analogDpadPreview,
        R.string.ecr_core_controller1_axisscale_desc to axisScalePreview,
        R.string.ecr_core_controller2_axisscale_desc to axisScalePreview,
        R.string.ecr_core_controller1_vibrationbias_desc to vibrationBiasPreview,
        R.string.ecr_core_controller2_vibrationbias_desc to vibrationBiasPreview,
        R.string.ecr_core_controller1_xscale_desc to gunScalePreview(vertical = false),
        R.string.ecr_core_controller2_xscale_desc to gunScalePreview(vertical = false),
        R.string.ecr_core_controller1_yscale_desc to gunScalePreview(vertical = true),
        R.string.ecr_core_controller2_yscale_desc to gunScalePreview(vertical = true),
        R.string.ecr_core_controller1_steeringdeadzone_desc to steeringDeadzonePreview,
        R.string.ecr_core_controller2_steeringdeadzone_desc to steeringDeadzonePreview,
        R.string.ecr_core_controller1_twistresponse_desc to twistResponsePreview,
        R.string.ecr_core_controller2_twistresponse_desc to twistResponsePreview,
        // Advanced.
        R.string.ecr_core_cpu_overclock_desc to overclockPreview,
        R.string.ecr_core_cpu_recompilermemoryexceptions_desc to memoryExceptionsPreview,
        R.string.ecr_core_cpu_recompilerblocklinking_desc to blockLinkingPreview,
        R.string.ecr_core_cpu_fastmemmode_desc to ps1FastmemPreview,
        R.string.ecr_core_cpu_fastmemrewrite_desc to fastmemRewritePreview,
        R.string.ecr_core_console_enable8mbram_desc to ram8mbPreview,
        R.string.ecr_core_hacks_oldmdecroutines_desc to oldMdecPreview,
        R.string.ecr_core_audio_fasthook_desc to ps1AudioBatchPreview.labeled(HELP_OFF_ON),
        R.string.ecr_core_main_savestatecompression_desc to stateCompressionPreview,
        R.string.ecr_core_logging_loglevel_desc to logLevelPreview,
        R.string.ecr_core_main_runaheadframecount_desc to runaheadPreview,
        // App options.
        R.string.help_app_icache to icachePreview,
        R.string.help_app_cdda to cddaPreview,
        R.string.help_app_multitap to multitapPreview,
        R.string.settings_help_memory_card_notifications to memoryCardNotificationsPreview,
        R.string.settings_help_patches_source_official to patchesSourcePreview,
        R.string.settings_target_fps_desc to targetFpsPreview,
    )
}
