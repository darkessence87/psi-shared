// Lists the system objects that IPC services left on this machine (Linux: /dev/shm) and
// removes those of the services no live process uses.
//
//   PSI_EXAMPLE_3.0_IPC_Objects            list
//   PSI_EXAMPLE_3.0_IPC_Objects --remove   remove what is not in use (see removeStaleObjects())
//
// On Windows there is nothing to list: the system removes an object with its last user.

#include <iostream>
#include <string>

#include "psi/shared/ipc/Maintenance.h"

int main(int argc, char **argv)
{
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
    const std::string mode = argc > 1 ? argv[1] : "";
#pragma clang diagnostic pop
    if (!mode.empty() && mode != "--remove") {
        std::cerr << "usage: " << "PSI_EXAMPLE_3.0_IPC_Objects [--remove]" << std::endl;
        return 2;
    }

    const auto services = psi::ipc::listSystemObjects();
    for (const auto &service : services) {
        std::cout << (service.inUse ? "in use  " : "stale   ") << service.service << "  " << service.objects.size()
                  << " objects, " << (service.bytes + 1023) / 1024 << " KB" << std::endl;
        for (const auto &object : service.objects) {
            std::cout << "          " << object << std::endl;
        }
    }
    if (services.empty()) {
        std::cout << "no IPC objects" << std::endl;
    }

    if (mode == "--remove") {
        const auto removed = psi::ipc::removeStaleObjects();
        std::cout << "removed " << removed.objects << " objects of " << removed.services << " services, "
                  << (removed.bytes + 1023) / 1024 << " KB" << std::endl;
    }
    return 0;
}
