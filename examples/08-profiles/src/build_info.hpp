#pragma once

#include <string>

// Two library sources, so that a unity build (`--profile ci`) has something to combine.
std::string checks();
std::string code_path();
