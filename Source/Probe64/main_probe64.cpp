// ============================================================================
//  JasonPark Bridge - Probe64/main_probe64.cpp
//  Win64 executable: JasonParkBridgeProbe64.exe
//    * --probe mode : isolated x64 VST2 metadata extraction (JSON on stdout)
//    * helper mode  : optional x64 sandbox helper (bridge.ini sandbox_x64 = 1)
// ============================================================================
#define JPB_HELPER_X64 1
#include "../Helper/HelperCore.h"

int main() {
    return jpb::helper::runHelperMain();
}
