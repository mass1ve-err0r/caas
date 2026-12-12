#include "routes.h"
#include "auth.h"

#include <drogon/drogon.h>
#include <iostream>
#include <string_view>
#include <sys/stat.h>


int main(int argc, char** argv)
{
    // The database now contains password hashes; create private files.
    umask(0077);

    if (argc != 1) {
        if (argc == 3 && std::string_view(argv[1]) == "--create-admin") {
            return CAAS::Authentication::create_admin(argv[2]);
        }

        std::cerr << "Usage: cobol-server [--create-admin USERNAME]\n";
        return 1;
    }

    CAAS::register_routes();

    drogon::app()
        .setServerHeaderField("Kestrel") // mask as Kestrel because you really cannot trust anyone online
        .setClientMaxBodySize(16 * 1024 * 1024)
        .addListener("0.0.0.0", 8080)
        .run();
}
