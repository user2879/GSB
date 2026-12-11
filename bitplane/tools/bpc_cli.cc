#include <exception>
#include <iostream>
#include <string>

#include "bitplane/convert.h"
#include "bitplane/descriptor.h"

int main(int argc, char** argv) {
    if (argc != 7) {
        std::cerr << "usage: " << (argc > 0 ? argv[0] : "bpc_cli")
                  << " <descriptor> <encoded.bin> <planes.bin> "
                     "<gathered.bin> <status.bin> <summary.json>\n";
        return 2;
    }
    try {
        const bitplane::BatchDescriptor descriptor =
            bitplane::load_descriptor(argv[1]);
        const bitplane::OutputPaths paths{
            argv[3], argv[4], argv[5], argv[6]};
        const bitplane::BatchResult result =
            bitplane::convert_batch(descriptor, argv[2], paths);

        std::cout << "records=" << descriptor.record_count
                  << " processed=" << result.processed_records
                  << " rejected=" << result.rejected_records
                  << " planes=" << result.plane_count
                  << " total_fields=" << result.total_fields
                  << " elapsed_s=" << result.timing.total_seconds
                  << " peak_rss_mib="
                  << (result.peak_resident_bytes / (1024.0 * 1024.0))
                  << '\n';
        return result.rejected_records > 0 ? 1 : 0;
    } catch (const std::exception& error) {
        std::cerr << "conversion failed: " << error.what() << '\n';
        return 3;
    }
}
