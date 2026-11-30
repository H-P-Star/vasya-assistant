Unicode true
Name "Vasya"
OutFile "${SETUP}"
RequestExecutionLevel user
InstallDir "$LOCALAPPDATA\Programs\VasyaNext"
InstallDirRegKey HKCU "Software\VasyaNext" "InstallLocation"
SetCompressor zlib

Page directory
Page instfiles
UninstPage uninstConfirm
UninstPage instfiles

Section
    SetOutPath "$INSTDIR"
    File /r "${STAGE}\*"
    WriteUninstaller "$INSTDIR\Uninstall.exe"
    CreateShortcut "$SMPROGRAMS\Vasya Next.lnk" "$INSTDIR\Vasya.exe"
    WriteRegStr HKCU "Software\VasyaNext" "InstallLocation" "$INSTDIR"
    WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\VasyaNext" "DisplayName" "Vasya"
    WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\VasyaNext" "UninstallString" '"$INSTDIR\Uninstall.exe"'
SectionEnd

Section "Uninstall"
    Delete "$SMPROGRAMS\Vasya Next.lnk"
    Delete "$INSTDIR\models\whisper.bin"
    Delete "$INSTDIR\licenses\whisper-LICENSE"
    Delete "$INSTDIR\licenses\whisper-model-LICENSE"
    Delete "$INSTDIR\Vasya.exe"
    Delete "$INSTDIR\README.md"
    Delete "$INSTDIR\Uninstall.exe"
    RMDir "$INSTDIR\models"
    RMDir "$INSTDIR\licenses"
    RMDir "$INSTDIR"
    DeleteRegValue HKCU "Software\VasyaNext" "InstallLocation"
    DeleteRegKey HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\VasyaNext"
SectionEnd
