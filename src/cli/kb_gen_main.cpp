#include <iostream>
#include <string>

#include "kb/generator.hpp"

using namespace kb;

int main(int argc, char** argv) {
    if (argc < 4) {
        std::cerr << "usage: kb_gen <out_records.txt> <out_roster.txt> "
                     "<out_lab.txt> [records] [combos] [seed]\n";
        return 2;
    }
    GenConfig cfg;
    if (argc >= 5) cfg.targetRecords = std::stoi(argv[4]);
    if (argc >= 6) cfg.comboCount = std::stoi(argv[5]);
    if (argc >= 7) cfg.seed = std::stoull(argv[6]);
    GeneratedData data = generateSeason(cfg);
    writeRecords(argv[1], data.records);
    writeRoster(argv[2], data.roster);
    writeLabFile(argv[3], data.lab);
    std::cout << "records=" << data.records.size()
              << " unique_saggars=" << data.lab.global.n
              << " combos=" << data.lab.combos.size() << "\n";
    return 0;
}
