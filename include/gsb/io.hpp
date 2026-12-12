#pragma once

#include <string>

#include "gsb/types.hpp"

namespace gsb {

void write_matrix(const std::string& path, const CsrMatrix& m);
CsrMatrix read_matrix(const std::string& path);

void write_batch(const std::string& path, const DenseBatch& b);
DenseBatch read_batch(const std::string& path);

void write_reference(const std::string& path, const std::vector<double>& y,
                     uint64_t rows, uint32_t K);
void read_reference_header(const std::string& path, uint64_t& rows,
                           uint32_t& K);
std::vector<double> read_reference(const std::string& path, uint64_t& rows,
                                   uint32_t& K);

void write_result(const std::string& path, const BatchResult& r, uint64_t rows,
                  uint32_t K);
BatchResult read_result(const std::string& path, uint64_t& rows, uint32_t& K);

// Streaming result writer: tiles are appended while the kernel runs, so the
// full M*K output is never resident simultaneously.
class StreamResultWriter {
public:
    StreamResultWriter(const std::string& path, uint64_t rows, uint32_t K);
    ~StreamResultWriter();
    StreamResultWriter(const StreamResultWriter&) = delete;
    StreamResultWriter& operator=(const StreamResultWriter&) = delete;

    void append_tile(uint32_t k_lo, uint32_t k_hi, const double* tile_y);
    void finish(const std::vector<WeightClass>& weight_class,
                const std::vector<DegenerateVertex>& degenerate);

private:
    std::FILE* f_;
    uint64_t rows_;
    uint32_t K_;
    uint32_t tile_count_ = 0;
};

// Verify a streaming file by reassembling one requested vector tile at a
// time; compares against the reference and returns the number of value
// mismatches plus class/degenerate consistency flags.
struct StreamVerifyReport {
    bool ok = false;
    uint64_t value_mismatches = 0;
    double max_abs_err = 0.0;
    double max_rel_err = 0.0;
    uint64_t class_mismatches = 0;
    uint64_t degenerate_missing = 0;
    uint64_t degenerate_extra = 0;
};
StreamVerifyReport verify_stream_file(const std::string& stream_path,
                                      const std::string& matrix_path,
                                      const std::string& batch_path,
                                      const std::string& ref_path);

std::size_t file_size(const std::string& path);

}  // namespace gsb
