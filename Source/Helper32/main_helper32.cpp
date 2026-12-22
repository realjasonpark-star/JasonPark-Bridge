// ============================================================================
//  JasonPark Bridge - Helper32/main_helper32.cpp
//  Win32 x86 executable: JasonParkBridgeHelper32.exe
//    * --probe mode   : isolated VST2 metadata extraction (JSON on stdout)
//    * helper mode    : shared-memory audio/control/GUI bridge for x86 VST2
// ============================================================================
#include "../Helper/HelperCore.h"

int main() {
    return jpb::helper::runHelperMain();
}
