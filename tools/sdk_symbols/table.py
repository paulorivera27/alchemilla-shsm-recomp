# SPDX-License-Identifier: GPL-3.0-or-later
"""The "Layer to cut" subsystems: the SDK functions that must be located."""

TABLE = {
    'Disc': [
        'DVDOpen', 'DVDFastOpen', 'DVDReadPrio', 'DVDReadAsyncPrio', 'DVDClose',
        'DVDGetCommandBlockStatus', 'DVDCancel', 'DVDCancelAsync', 'DVDConvertPathToEntrynum',
        'DVDReadAsync', 'DVDRead', 'DVDSeek', 'DVDSeekAsync', 'DVDReadDir', 'DVDOpenDir',
        'DVDCloseDir', 'DVDGetFileInfoStatus', 'DVDChangeDir', 'DVDGetCurrentDir',
    ],
    'Saves (NAND)': [
        'NANDOpen', 'NANDPrivateOpen', 'NANDOpenAsync', 'NANDPrivateOpenAsync',
        'NANDRead', 'NANDReadAsync', 'NANDWrite', 'NANDWriteAsync', 'NANDSeek', 'NANDSeekAsync',
        'NANDClose', 'NANDCloseAsync', 'NANDCreate', 'NANDCreateAsync', 'NANDPrivateCreateAsync',
        'NANDDelete', 'NANDDeleteAsync', 'NANDPrivateDeleteAsync', 'NANDGetLength', 'NANDGetLengthAsync',
        'NANDCheck', 'NANDCheckAsync', 'NANDGetStatus', 'NANDPrivateGetStatusAsync', 'NANDInit', 'NANDGetHomeDir',
    ],
    'Wii Remote': [
        'KPADRead', 'KPADReadEx', 'KPADInit', 'KPADInitEx', 'KPADSetSamplingCallback',
        'WPADProbe', 'WPADGetStatus', 'WPADControlMotor', 'WPADControlSpeaker',
        'WPADSetConnectCallback', 'WPADSetExtensionCallback', 'WPADRead', 'WPADInit',
        'WPADSetDataFormat', 'WPADGetDataFormat', 'KPADSetConnectCallback',
    ],
    'System config': [
        'SCGetAspectRatio', 'SCGetLanguage', 'SCGetEuRgb60Mode', 'SCGetProgressiveMode',
        'SCGetSoundMode', 'SCGetProductArea', 'SCCheckStatus', 'SCInit', 'SCGetStatus',
    ],
    'ES/STM/IPC': [
        'IPCCltInit', 'IOS_Open', 'IOS_OpenAsync', 'IOS_Close', 'IOS_Ioctl', 'IOS_Ioctlv',
        '__OSInitSTM', 'ESP_GetTitleId', '__OSGetDIConfig', 'IPCiProfInit',
    ],
    'Graphics (VI)': [
        'VISetNextFrameBuffer', 'VIFlush', 'VIWaitForRetrace', 'VIConfigure', 'VIGetRetraceCount',
        'VISetBlack', 'VIInit', 'VISetPreRetraceCallback', 'VISetPostRetraceCallback', 'VIGetTvFormat',
    ],
    'Audio (AX)': [
        'AXInit', 'AXQuit', 'AXRegisterCallback', 'AXRegisterAuxACallback', 'AXGetVoice',
        'AXAcquireVoice', 'AXFreeVoice', 'AXSetVoiceState', 'AXSetVoiceSrc', 'AXSetVoiceSrcType',
        'AXSetVoiceVe', 'AXSetVoiceLpf', 'AXSetVoiceAddr', 'AXSetVoiceLoop', 'AXSetVoiceEndAddr',
        'AXSetVoiceLoopAddr', 'AXSetVoiceAdpcm', 'AXSetVoiceAdpcmLoop', 'AXGetMaxVoices',
    ],
    'OS': [
        'OSGetTime', 'OSGetTick', 'OSSetAlarm', 'OSCreateAlarm', 'OSCancelAlarm',
        '__OSDispatchInterrupt', 'OSEnableInterrupts', 'OSDisableInterrupts', 'OSRestoreInterrupts',
        'OSGetCurrentThread', 'OSYieldThread', 'OSSleepThread', 'OSWakeupThread',
    ],
    'GX (presentation subset)': [
        'GXInit', 'GXCallDisplayList', 'GXBegin', 'GXEnd', 'GXSetArray', 'GXDrawDone',
        'GXSetDrawDone', 'GXFlush', 'GXSetViewport', 'GXSetScissor', 'GXSetProjection',
        'GXLoadPosMtxImm', 'GXSetVtxDesc', 'GXSetVtxAttrFmt', 'GXSetTevOp', 'GXSetChanCtrl',
        'GXLoadTexObj', 'GXInitTexObj', 'GXInitTlutObj', 'GXLoadTlut', 'GXSetCopyFilter',
        'GXCopyDisp', 'GXCopyTex', 'GXSetTexCopySrc', 'GXSetTexCopyDst', 'GXPokeARGB',
    ],
}


def all_names():
    """Every function name in the table."""
    out = []
    for names in TABLE.values():
        out.extend(names)
    return out
