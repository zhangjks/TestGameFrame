#include "ds_player_app.h"

int main() {
    ice::Framework fw;
    ice::DsPlayerApp app;
    app.SetFramework(&fw);
    return fw.Run(&app);
}
