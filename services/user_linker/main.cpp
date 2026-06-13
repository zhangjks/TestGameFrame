#include "user_linker_app.h"

int main() {
    ice::Framework fw;
    ice::UserLinkerApp app;
    app.SetFramework(&fw);
    return fw.Run(&app);
}
