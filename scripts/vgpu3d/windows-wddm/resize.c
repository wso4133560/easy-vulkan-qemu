// Run only in the interactive lab guest. Never persist a mode to the registry.
#include <windows.h>
#include <stdio.h>

int main(void)
{
    DEVMODEW original={0}, mode={0};
    original.dmSize=mode.dmSize=sizeof(mode);
    DISPLAY_DEVICEW adapter={.cb=sizeof(adapter)};
    if (!EnumDisplayDevicesW(NULL,0,&adapter,0) ||
        !(adapter.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) ||
        !wcsstr(adapter.DeviceID,L"VEN_1AF4&DEV_1050") ||
        !EnumDisplaySettingsW(NULL,ENUM_CURRENT_SETTINGS,&original)) return 1;
    FILE *log=fopen("COM1","w");
    if (!log) return 2;
    for (DWORD i=0;EnumDisplaySettingsW(NULL,i,&mode);++i) {
        if (mode.dmBitsPerPel!=32 || mode.dmPelsWidth<800 || mode.dmPelsHeight<600 ||
            mode.dmPelsWidth>1920 || mode.dmPelsHeight>1080 ||
            (mode.dmPelsWidth==original.dmPelsWidth && mode.dmPelsHeight==original.dmPelsHeight) ||
            ChangeDisplaySettingsW(&mode,CDS_TEST)!=DISP_CHANGE_SUCCESSFUL) continue;
        if (ChangeDisplaySettingsW(&mode,CDS_FULLSCREEN)!=DISP_CHANGE_SUCCESSFUL) continue;
        fprintf(log,"RESIZE active=%lux%lu\n",mode.dmPelsWidth,mode.dmPelsHeight);
        fflush(log);
        for (int j=0;j<12;j++) {
            printf("Testing %lux%lu   %d\n",mode.dmPelsWidth,mode.dmPelsHeight,j);
            Sleep(700);
        }
        LONG rc=ChangeDisplaySettingsW(&original,0);
        fprintf(log,"RESIZE restored=%lux%lu result=%ld\n",original.dmPelsWidth,original.dmPelsHeight,rc);
        fclose(log);
        return rc!=DISP_CHANGE_SUCCESSFUL;
    }
    fprintf(log,"RESIZE no supported alternate mode\n");
    fclose(log);
    return 3;
}
