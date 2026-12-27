#include "app.h"
#include <iostream>
int main(int argc, char** argv) {
    try {
        auto options = parse(argc, argv);
        if (options.help) {
            usage();
            return 0;
        }
        return run(options);
    } catch (const std::exception& e) {
        std::cerr << "fatal: " << e.what() << "\n";
        return 1;
    }
}
