#include "client_ui.h"

#include <windows.h>

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
  return rdp::client::RunClientUi(instance);
}
