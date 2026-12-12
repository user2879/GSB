#include "gsb/io.hpp"

#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <sys/stat.h>

#include <algorithm>
#include <cmath>

#include "gsb/kernel.hpp"

namespace gsb {

namespace {

class File {
public:
    File(const std::string& path, const char* mode) : path_(path) {
        f_ = std::fopen(path.c_str(), mode);
        if (!f_) {
            throw std::runtime_error("cannot open file: " + path);
        }
    }
    ~File() {
        if (f_) std::fclose(f_);
    }
    File(const File&) = delete;
    File& operator=(const File&) = delete;

    void write_bytes(const void* p, std::size_t n) {
        if (std::fwrite(p, 1, n, f_) != n) {
            throw std::runtime_error("write failed: " + path_);
        }
    }
    void read_bytes(void* p, std::size_t n) {
        if (std::fread(p, 1, n, f_) != n) {
            throw std::runtime_error("short read: " + path_);
        }
    }
    template <typename T>
    void write_pod(const T& v) {
        write_bytes(&v, sizeof(T));
    }
    template <typename T>
    T read_pod() {
        T v{};
        read_bytes(&v, sizeof(T));
        return v;
    }
    void expect_magic(const char (&expected)[8]) {
        char got[8];
        read_bytes(got, 8);
        if (std::memcmp(got, expected, 8) != 0) {
            throw std::runtime_error("bad magic in file: " + path_);
        }
    }

private:
    std::FILE* f_;
    std::string path_;
};

}  // namespace

std::size_t dtype_size(DType dt) {
    return dt == DType::kF32 ? sizeof(float) : sizeof(double);
}

const char* dtype_name(DType dt) {
    return dt == DType::kF32 ? "f32" : "f64";
}

void write_matrix(const std::string& path, const CsrMatrix& m) {
    File f(path, "wb");
    f.write_bytes(kMatrixMagic, 8);
    f.write_pod(static_cast<uint32_t>(m.value_type));
    f.write_pod(m.rows);
    f.write_pod(m.cols);
    const uint64_t nnz = m.nnz();
    f.write_pod(nnz);
    f.write_bytes(m.row_ptr.data(), (m.rows + 1) * sizeof(uint64_t));
    f.write_bytes(m.col_idx.data(), nnz * sizeof(uint32_t));
    if (m.value_type == DType::kF32) {
        f.write_bytes(m.val_f32.data(), nnz * sizeof(float));
    } else {
        f.write_bytes(m.val_f64.data(), nnz * sizeof(double));
    }
}

CsrMatrix read_matrix(const std::string& path) {
    File f(path, "rb");
    f.expect_magic(kMatrixMagic);
    CsrMatrix m;
    m.value_type = static_cast<DType>(f.read_pod<uint32_t>());
    m.rows = f.read_pod<uint64_t>();
    m.cols = f.read_pod<uint32_t>();
    const uint64_t nnz = f.read_pod<uint64_t>();
    m.row_ptr.resize(m.rows + 1);
    f.read_bytes(m.row_ptr.data(), (m.rows + 1) * sizeof(uint64_t));
    m.col_idx.resize(nnz);
    f.read_bytes(m.col_idx.data(), nnz * sizeof(uint32_t));
    if (m.value_type == DType::kF32) {
        m.val_f32.resize(nnz);
        f.read_bytes(m.val_f32.data(), nnz * sizeof(float));
    } else {
        m.val_f64.resize(nnz);
        f.read_bytes(m.val_f64.data(), nnz * sizeof(double));
    }
    return m;
}

void write_batch(const std::string& path, const DenseBatch& b) {
    File f(path, "wb");
    f.write_bytes(kBatchMagic, 8);
    f.write_pod(static_cast<uint32_t>(b.value_type));
    f.write_pod(b.rows);
    f.write_pod(b.K);
    const std::size_t n = static_cast<std::size_t>(b.rows) * b.K;
    if (b.value_type == DType::kF32) {
        f.write_bytes(b.x_f32.data(), n * sizeof(float));
    } else {
        f.write_bytes(b.x_f64.data(), n * sizeof(double));
    }
}

DenseBatch read_batch(const std::string& path) {
    File f(path, "rb");
    f.expect_magic(kBatchMagic);
    DenseBatch b;
    b.value_type = static_cast<DType>(f.read_pod<uint32_t>());
    b.rows = f.read_pod<uint32_t>();
    b.K = f.read_pod<uint32_t>();
    const std::size_t n = static_cast<std::size_t>(b.rows) * b.K;
    if (b.value_type == DType::kF32) {
        b.x_f32.resize(n);
        f.read_bytes(b.x_f32.data(), n * sizeof(float));
    } else {
        b.x_f64.resize(n);
        f.read_bytes(b.x_f64.data(), n * sizeof(double));
    }
    return b;
}

void write_reference(const std::string& path, const std::vector<double>& y,
                     uint64_t rows, uint32_t K) {
    File f(path, "wb");
    f.write_bytes(kRefMagic, 8);
    f.write_pod(rows);
    f.write_pod(K);
    f.write_bytes(y.data(), static_cast<std::size_t>(rows) * K *
                                sizeof(double));
}

std::vector<double> read_reference(const std::string& path, uint64_t& rows,
                                   uint32_t& K) {
    File f(path, "rb");
    f.expect_magic(kRefMagic);
    rows = f.read_pod<uint64_t>();
    K = f.read_pod<uint32_t>();
    std::vector<double> y(static_cast<std::size_t>(rows) * K);
    f.read_bytes(y.data(), y.size() * sizeof(double));
    return y;
}

void read_reference_header(const std::string& path, uint64_t& rows,
                           uint32_t& K) {
    File f(path, "rb");
    f.expect_magic(kRefMagic);
    rows = f.read_pod<uint64_t>();
    K = f.read_pod<uint32_t>();
}

void write_result(const std::string& path, const BatchResult& r, uint64_t rows,
                  uint32_t K) {
    File f(path, "wb");
    f.write_bytes(kOutMagic, 8);
    f.write_pod(rows);
    f.write_pod(K);
    f.write_bytes(r.y.data(), static_cast<std::size_t>(rows) * K *
                                  sizeof(double));
    std::vector<uint8_t> cls(rows);
    for (uint64_t i = 0; i < rows; ++i) {
        cls[i] = static_cast<uint8_t>(r.weight_class[i]);
    }
    f.write_bytes(cls.data(), rows);
    f.write_pod(static_cast<uint64_t>(r.degenerate.size()));
    for (const auto& d : r.degenerate) {
        f.write_pod(d.vertex_id);
        f.write_pod(static_cast<uint8_t>(d.weight_class));
    }
}

BatchResult read_result(const std::string& path, uint64_t& rows, uint32_t& K) {
    File f(path, "rb");
    f.expect_magic(kOutMagic);
    rows = f.read_pod<uint64_t>();
    K = f.read_pod<uint32_t>();
    BatchResult r;
    r.y.resize(static_cast<std::size_t>(rows) * K);
    f.read_bytes(r.y.data(), r.y.size() * sizeof(double));
    r.weight_class.resize(rows);
    std::vector<uint8_t> cls(rows);
    f.read_bytes(cls.data(), rows);
    for (uint64_t i = 0; i < rows; ++i) {
        r.weight_class[i] = static_cast<WeightClass>(cls[i]);
    }
    const uint64_t nd = f.read_pod<uint64_t>();
    r.degenerate.resize(nd);
    for (uint64_t i = 0; i < nd; ++i) {
        r.degenerate[i].vertex_id = f.read_pod<uint64_t>();
        r.degenerate[i].weight_class =
            static_cast<WeightClass>(f.read_pod<uint8_t>());
    }
    return r;
}

std::size_t file_size(const std::string& path) {
    struct stat st {};
    if (stat(path.c_str(), &st) != 0) {
        throw std::runtime_error("stat failed: " + path);
    }
    return static_cast<std::size_t>(st.st_size);
}

StreamResultWriter::StreamResultWriter(const std::string& path, uint64_t rows,
                                       uint32_t K)
    : f_(std::fopen(path.c_str(), "wb")), rows_(rows), K_(K) {
    if (!f_) throw std::runtime_error("cannot open file: " + path);
    if (std::fwrite(kStreamMagic, 1, 8, f_) != 8) {
        throw std::runtime_error("write failed: " + path);
    }
    uint32_t placeholder_tiles = 0;
    std::fwrite(&rows_, sizeof(uint64_t), 1, f_);
    std::fwrite(&K_, sizeof(uint32_t), 1, f_);
    std::fwrite(&placeholder_tiles, sizeof(uint32_t), 1, f_);
}

StreamResultWriter::~StreamResultWriter() {
    if (f_) std::fclose(f_);
}

void StreamResultWriter::append_tile(uint32_t k_lo, uint32_t k_hi,
                                     const double* tile_y) {
    const uint32_t kcnt = k_hi - k_lo;
    std::fwrite(&k_lo, sizeof(uint32_t), 1, f_);
    std::fwrite(&k_hi, sizeof(uint32_t), 1, f_);
    const std::size_t n = static_cast<std::size_t>(rows_) * kcnt;
    if (std::fwrite(tile_y, sizeof(double), n, f_) != n) {
        throw std::runtime_error("tile write failed");
    }
    ++tile_count_;
}

void StreamResultWriter::finish(
    const std::vector<WeightClass>& weight_class,
    const std::vector<DegenerateVertex>& degenerate) {
    std::vector<uint8_t> cls(rows_);
    for (uint64_t i = 0; i < rows_; ++i) {
        cls[i] = static_cast<uint8_t>(weight_class[i]);
    }
    std::fwrite(cls.data(), 1, rows_, f_);
    const uint64_t nd = degenerate.size();
    std::fwrite(&nd, sizeof(uint64_t), 1, f_);
    for (const auto& d : degenerate) {
        std::fwrite(&d.vertex_id, sizeof(uint64_t), 1, f_);
        const uint8_t c = static_cast<uint8_t>(d.weight_class);
        std::fwrite(&c, 1, 1, f_);
    }
    // Patch the tile count in the header.
    std::fseek(f_, 8 + sizeof(uint64_t) + sizeof(uint32_t), SEEK_SET);
    std::fwrite(&tile_count_, sizeof(uint32_t), 1, f_);
    std::fclose(f_);
    f_ = nullptr;
}

StreamVerifyReport verify_stream_file(const std::string& stream_path,
                                      const std::string& matrix_path,
                                      const std::string& batch_path,
                                      const std::string& ref_path) {
    StreamVerifyReport rep;
    const CsrMatrix m = read_matrix(matrix_path);
    const DenseBatch b = read_batch(batch_path);
    uint64_t rrows;
    uint32_t rK;
    const std::vector<double> ref = read_reference(ref_path, rrows, rK);

    std::FILE* f = std::fopen(stream_path.c_str(), "rb");
    if (!f) throw std::runtime_error("cannot open " + stream_path);
    auto read_pod = [&](void* p, std::size_t n, const char* what) {
        if (std::fread(p, 1, n, f) != n) {
            std::fclose(f);
            throw std::runtime_error(std::string("short read: ") + what);
        }
    };
    char magic[8];
    if (std::fread(magic, 1, 8, f) != 8 ||
        std::memcmp(magic, kStreamMagic, 8) != 0) {
        std::fclose(f);
        throw std::runtime_error("bad stream magic");
    }
    uint64_t rows;
    uint32_t K, tile_count;
    read_pod(&rows, sizeof(uint64_t), "rows");
    read_pod(&K, sizeof(uint32_t), "K");
    read_pod(&tile_count, sizeof(uint32_t), "tile_count");
    if (rows != m.rows || K != b.K || rrows != m.rows || rK != b.K) {
        std::fclose(f);
        throw std::runtime_error("stream dimension mismatch");
    }

    std::vector<double> tile(static_cast<std::size_t>(m.rows) * K);
    for (uint32_t ti = 0; ti < tile_count; ++ti) {
        uint32_t lo, hi;
        read_pod(&lo, sizeof(uint32_t), "tile lo");
        read_pod(&hi, sizeof(uint32_t), "tile hi");
        const uint32_t kcnt = hi - lo;
        std::vector<double> buf(static_cast<std::size_t>(m.rows) * kcnt);
        if (std::fread(buf.data(), sizeof(double), buf.size(), f) !=
            buf.size()) {
            std::fclose(f);
            throw std::runtime_error("short tile read");
        }
        for (uint64_t r = 0; r < m.rows; ++r) {
            for (uint32_t k = 0; k < kcnt; ++k) {
                const double got =
                    buf[r * kcnt + k];
                tile[r * K + (lo + k)] = got;
                const double rv = ref[r * K + (lo + k)];
                const double abs_err = std::fabs(got - rv);
                rep.max_abs_err = std::max(rep.max_abs_err, abs_err);
                if (abs_err > 1e-9) ++rep.value_mismatches;
                if (std::fabs(rv) >= 1e-8 && std::fabs(rv) <= 1e8) {
                    const double rel = abs_err / std::fabs(rv);
                    rep.max_rel_err = std::max(rep.max_rel_err, rel);
                    if (rel > 1e-12) ++rep.value_mismatches;
                }
            }
        }
    }

    std::vector<uint8_t> cls(rows);
    read_pod(cls.data(), rows, "classes");
    for (uint64_t r = 0; r < rows; ++r) {
        // Re-derive the expected class from the matrix weights.
        double sum = 0.0, mx = 0.0;
        for (uint64_t p = m.row_ptr[r]; p < m.row_ptr[r + 1]; ++p) {
            const double a = std::fabs(m.value(p));
            sum += a;
            mx = std::max(mx, a);
        }
        const WeightClass expect =
            (sum == 0.0 || m.row_ptr[r + 1] - m.row_ptr[r] <= 1 ||
             mx / sum >= kDominantRatio)
                ? WeightClass::kSingleDominant
                : WeightClass::kMultiMixed;
        if (static_cast<WeightClass>(cls[r]) != expect) {
            ++rep.class_mismatches;
        }
    }
    uint64_t nd;
    read_pod(&nd, sizeof(uint64_t), "degenerate count");
    std::vector<uint8_t> expect_degen(rows, 0);
    // Expected degenerate set recomputed independently below.
    (void)expect_degen;
    std::vector<uint8_t> got_degen(rows, 0);
    for (uint64_t i = 0; i < nd; ++i) {
        uint64_t vid;
        uint8_t c;
        read_pod(&vid, sizeof(uint64_t), "degenerate id");
        read_pod(&c, 1, "degenerate class");
        if (vid < rows) got_degen[vid] = 1;
        if (c != cls[vid]) ++rep.class_mismatches;
    }
    std::fclose(f);

    // Independently derive the expected degenerate vertices from the batch.
    const auto vin = analyze_batch(b);
    for (uint32_t k = 0; k < K; ++k) {
        if (vin[k].kind == VectorKind::kAllZero) {
            std::fill(expect_degen.begin(), expect_degen.end(), 1);
        } else if (vin[k].kind == VectorKind::kSingleNonZero) {
            for (uint64_t r = 0; r < rows; ++r) {
                for (uint64_t p = m.row_ptr[r]; p < m.row_ptr[r + 1]; ++p) {
                    if (m.col_idx[p] == vin[k].bone) {
                        expect_degen[r] = 1;
                        break;
                    }
                }
            }
        }
    }
    for (uint64_t r = 0; r < rows; ++r) {
        if (expect_degen[r] && !got_degen[r]) ++rep.degenerate_missing;
        if (!expect_degen[r] && got_degen[r]) ++rep.degenerate_extra;
    }

    rep.ok = rep.value_mismatches == 0 && rep.class_mismatches == 0 &&
             rep.degenerate_missing == 0 && rep.degenerate_extra == 0;
    return rep;
}

}  // namespace gsb
