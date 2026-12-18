#include "falcon/worldgen/beardifier.hpp"

#include "falcon/worldgen/java_math.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>

namespace falcon::worldgen {
namespace {

// Beardifier.BEARD_KERNEL: a 24 x 24 x 24 table, [z][x][y], of exp(-(x^2 + (y + 0.5)^2 + z^2) / 16) with the coordinates
// taken 12 off the middle of the table. Built once, at the first sample.
constexpr int kKernelRadius = 12;
constexpr int kKernelSize = 2 * kKernelRadius;
struct Kernel {
    float value[kKernelSize * kKernelSize * kKernelSize];
    Kernel() {
        for (int z = 0; z < kKernelSize; ++z) {
            for (int x = 0; x < kKernelSize; ++x) {
                for (int y = 0; y < kKernelSize; ++y) {
                    const double dx = x - kKernelRadius;
                    const double dy = y - kKernelRadius + 0.5;
                    const double dz = z - kKernelRadius;
                    // Beardifier.computeBeardContribution(int, double, int): e^(-(dx^2 + dy^2 + dz^2) / 16).
                    value[z * kKernelSize * kKernelSize + x * kKernelSize + y] = static_cast<float>(std::pow(2.718281828459045, -(dx * dx + dy * dy + dz * dz) / 16.0));
                }
            }
        }
    }
};

const Kernel& kernel() {
    static const Kernel table;
    return table;
}

int imax(int a, int b) { return a > b ? a : b; }

// Mth.lengthSquared(float, float, float).
float lengthSquared(float x, float y, float z) { return x * x + y * y + z * z; }

// Mth.fastInvSqrt(double): the Quake inverse square root, with Java's own constant and one Newton step.
double fastInvSqrt(double x) {
    const double half = 0.5 * x;
    std::int64_t bits;
    static_assert(sizeof(bits) == sizeof(double));
    std::memcpy(&bits, &x, sizeof(bits));
    bits = 6910469410427058090LL - (bits >> 1);
    std::memcpy(&x, &bits, sizeof(bits));
    x *= 1.5 - half * x * x;
    return x;
}

// Beardifier.getBuryContribution: 0 past six blocks, else 1 - distance / 6.
float buryContribution(float dx, float dy, float dz) {
    const float d = lengthSquared(dx, dy, dz);
    if (d >= 36.0f) return 0.0f;
    return 1.0f - std::sqrt(d) / 6.0f;
}

// Beardifier.getBeardContribution: the kernel cell at (dx, adjust, dz), scaled by how far the point is off the kernel's
// middle in y (dy), with the 12-block range test on the three first arguments.
float beardContribution(int dx, int adjust, int dz, int dy) {
    const int a = dx + kKernelRadius, b = adjust + kKernelRadius, c = dz + kKernelRadius;
    if (a < 0 || a >= kKernelSize || b < 0 || b >= kKernelSize || c < 0 || c >= kKernelSize) return 0.0f;
    const float e = static_cast<float>(dy) + 0.5f;
    const float distance = lengthSquared(static_cast<float>(dx), e, static_cast<float>(dz));
    const float scale = (-e) * static_cast<float>(fastInvSqrt(static_cast<double>(distance) / 2.0)) / 2.0f;
    return scale * kernel().value[c * kKernelSize * kKernelSize + a * kKernelSize + b];
}

}  // namespace

Beardifier::Beardifier(std::vector<BeardPiece> pieces, std::vector<BeardJunction> junctions) : pieces_(std::move(pieces)), junctions_(std::move(junctions)) {
    bool first = true;
    const auto include = [&](int x0, int y0, int z0, int x1, int y1, int z1) {
        if (first) {
            x0_ = x0;
            y0_ = y0;
            z0_ = z0;
            x1_ = x1;
            y1_ = y1;
            z1_ = z1;
            first = false;
            return;
        }
        x0_ = std::min(x0_, x0);
        y0_ = std::min(y0_, y0);
        z0_ = std::min(z0_, z0);
        x1_ = std::max(x1_, x1);
        y1_ = std::max(y1_, y1);
        z1_ = std::max(z1_, z1);
    };
    for (const BeardPiece& piece : pieces_) include(piece.x0, piece.y0, piece.z0, piece.x1, piece.y1, piece.z1);
    for (const BeardJunction& junction : junctions_) include(junction.x, junction.y, junction.z, junction.x, junction.y, junction.z);
}

float Beardifier::sample(int x, int y, int z) const {
    if (x < x0_ || x > x1_ || y < y0_ || y > y1_ || z < z0_ || z > z1_) return 0.0f;
    return sampleUnchecked(x, y, z);
}

float Beardifier::sampleUnchecked(int x, int y, int z) const {
    float value = 0.0f;
    for (const BeardPiece& piece : pieces_) {
        const int dx = imax(0, imax(piece.x0 - x, x - piece.x1));
        const int dz = imax(0, imax(piece.z0 - z, z - piece.z1));
        const int pieceTop = piece.y0 + piece.groundDelta;  // box.minY + groundLevelDelta
        const int dy = y - pieceTop;
        const int adjust = [&]() -> int {
            switch (piece.adjustment) {
                case TerrainAdjustment::None: return 0;
                case TerrainAdjustment::Bury:
                case TerrainAdjustment::BeardThin: return dy;
                case TerrainAdjustment::BeardBox: return imax(0, imax(pieceTop - y, y - piece.y1));
                case TerrainAdjustment::Encapsulate: return imax(0, imax(piece.y0 - y, y - piece.y1));
            }
            return 0;
        }();
        switch (piece.adjustment) {
            case TerrainAdjustment::None: break;
            case TerrainAdjustment::Bury:
            case TerrainAdjustment::BeardThin: value += buryContribution(static_cast<float>(dx), static_cast<float>(adjust) / 2.0f, static_cast<float>(dz)); break;
            case TerrainAdjustment::BeardBox: value += beardContribution(dx, adjust, dz, dy) * 0.8f; break;
            case TerrainAdjustment::Encapsulate:
                value += buryContribution(static_cast<float>(dx) / 2.0f, static_cast<float>(adjust) / 2.0f, static_cast<float>(dz) / 2.0f) * 0.8f;
                break;
        }
    }
    for (const BeardJunction& junction : junctions_) {
        const int dx = x - junction.x;
        const int dy = y - junction.y;
        const int dz = z - junction.z;
        value += beardContribution(dx, dy, dz, dy) * 0.4f;
    }
    return value;
}

namespace {
thread_local const Beardifier* g_threadBeard = nullptr;
}

void setThreadBeardifier(const Beardifier* beard) { g_threadBeard = beard; }
const Beardifier* threadBeardifier() { return g_threadBeard; }

namespace {
std::mutex& providerMutex() {
    static std::mutex mutex;
    return mutex;
}
std::shared_ptr<const BeardProvider>& provider() {
    static std::shared_ptr<const BeardProvider> slot;
    return slot;
}
int g_nextToken = 1;
int g_currentToken = 0;
}  // namespace

int setBeardProvider(BeardProvider newProvider) {
    std::lock_guard<std::mutex> lock(providerMutex());
    provider() = std::make_shared<const BeardProvider>(std::move(newProvider));
    g_currentToken = g_nextToken++;
    return g_currentToken;
}

std::shared_ptr<const BeardProvider> beardProvider() {
    std::lock_guard<std::mutex> lock(providerMutex());
    return provider();
}

void clearBeardProvider(int token) {
    std::lock_guard<std::mutex> lock(providerMutex());
    if (token != 0 && token != g_currentToken) return;
    provider().reset();
    g_currentToken = 0;
}

}  // namespace falcon::worldgen
