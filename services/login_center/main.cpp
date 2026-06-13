#include "login_center_app.h"

int main() {
    ice::Framework fw;
    ice::LoginCenterApp app;
    app.SetFramework(&fw);
    return fw.Run(&app);
}
