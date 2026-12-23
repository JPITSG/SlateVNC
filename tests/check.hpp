#pragma once
#include <cstdlib>
#include <iostream>

#define CHECK(test)                                                                                          \
    do {                                                                                                     \
        if (!(test)) {                                                                                       \
            std::cerr << "Failed at " << __FILE__ << ":" << __LINE__ << ": " #test "\n";                     \
            std::exit(1);                                                                                    \
        }                                                                                                    \
    } while (0)
