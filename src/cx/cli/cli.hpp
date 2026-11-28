#pragma once

namespace cx::cli {

/// Entry point of the `cx` command line. Returns the process exit code.
int main(int argc, char** argv);

/// Entry point of `cx-registry`, the registry server (roadmap 20).
int registry_main(int argc, char** argv);

} // namespace cx::cli
