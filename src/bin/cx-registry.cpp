#include "cx/cli/cli.hpp"

// cx-registry: a small self-hosted registry server (see src/cx/registry/server.hpp).
int main(int argc, char** argv) {
    return cx::cli::registry_main(argc, argv);
}
