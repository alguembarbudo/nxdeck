#include "ui.h"
#include "util.h"

int main(int argc, char** argv) {
  (void)argc;
  (void)argv;
  nx::App app;
  if (!app.init()) {
    nx::logMsg("nxdeck: init failed, exiting");
    app.shutdown();
    return 1;
  }
  app.run();
  app.shutdown();
  return 0;
}
