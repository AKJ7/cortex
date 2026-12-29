#include <pathkit/pathkit.hpp>

#include <iostream>
#include <string>
#include <vector>

int main(int argc, char **argv) {
    if (argc == 1) {
        std::cout << "temporary files go to " << pathkit::temp_directory() << '\n';
        return 0;
    }
    std::cout << pathkit::join(std::vector<std::string>(argv + 1, argv + argc)) << '\n';
}
