#include "game_server_app.h"

int main() {
    ice::Framework fw;
    ice::GameServerApp app;
    app.SetFramework(&fw);
    return fw.Run(&app);
}
