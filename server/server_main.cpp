#include "server_ui.h"

#include <windows.h>

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
  return rdp::server::RunServerUi(instance);
}
