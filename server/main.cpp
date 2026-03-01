#include <crow.h>
#include <pcl/io/pcd_io.h>
#include <pcl/common/common.h>
#include <pcl/point_types.h>
#include <pcl/features/normal_3d_omp.h>
#include <Eigen/Dense>
#include <Eigen/Geometry>
#include <nlohmann/json.hpp>
#include <mutex>
#include <vector>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <cstring>
#include <cmath>
#include <string>
#include <algorithm>
#include <optional>
#include <functional>
#include <chrono>
#include <sstream>
#include <deque>

using json = nlohmann::json;

using Vec2 = Eigen::Vector2f;
using Vec3 = Eigen::Vector3f;
using Vec3d = Eigen::Vector3d;
using Quat = Eigen::Quaternionf;
using Mat3 = Eigen::Matrix3f;
using Mat3d = Eigen::Matrix3d;
using Mat4 = Eigen::Matrix4f;

// ════════════════════════════════════════════════════════════════════════════
// §1  COORDINATE SYSTEMS — WGS84, ECEF, ENU
// ════════════════════════════════════════════════════════════════════════════

// WGS84 ellipsoid constants
constexpr double WGS84_A  = 6378137.0;            // semi-major axis (m)
constexpr double WGS84_F  = 1.0 / 298.257223563;  // flattening
constexpr double WGS84_B  = WGS84_A * (1.0 - WGS84_F);
constexpr double WGS84_E2 = 1.0 - (WGS84_B * WGS84_B) / (WGS84_A * WGS84_A);

struct WGS84 {
    double lat_deg;  // latitude  in degrees
    double lon_deg;  // longitude in degrees
    double alt_m;    // altitude  above ellipsoid in meters
};

struct ECEF {
    double x, y, z;  // meters from Earth center

    Vec3d vec() const { return Vec3d(x, y, z); }
};

// WGS84 → ECEF
ECEF wgs84ToECEF(const WGS84& g) {
    double lat = g.lat_deg * M_PI / 180.0;
    double lon = g.lon_deg * M_PI / 180.0;
    double sin_lat = std::sin(lat);
    double cos_lat = std::cos(lat);
    double sin_lon = std::sin(lon);
    double cos_lon = std::cos(lon);

    double N = WGS84_A / std::sqrt(1.0 - WGS84_E2 * sin_lat * sin_lat);

    return {
        (N + g.alt_m) * cos_lat * cos_lon,
        (N + g.alt_m) * cos_lat * sin_lon,
        (N * (1.0 - WGS84_E2) + g.alt_m) * sin_lat
    };
}

// ECEF → WGS84 (Bowring iterative)
WGS84 ecefToWGS84(const ECEF& e) {
    double p = std::sqrt(e.x * e.x + e.y * e.y);
    double lon = std::atan2(e.y, e.x);
    double lat = std::atan2(e.z, p * (1.0 - WGS84_E2));

    for (int i = 0; i < 10; ++i) {
        double sin_lat = std::sin(lat);
        double N = WGS84_A / std::sqrt(1.0 - WGS84_E2 * sin_lat * sin_lat);
        lat = std::atan2(e.z + WGS84_E2 * N * sin_lat, p);
    }

    double sin_lat = std::sin(lat);
    double N = WGS84_A / std::sqrt(1.0 - WGS84_E2 * sin_lat * sin_lat);
    double alt = p / std::cos(lat) - N;

    return {lat * 180.0 / M_PI, lon * 180.0 / M_PI, alt};
}

// Rotation matrix: ECEF → local ENU at a given WGS84 origin
Mat3d ecefToENURotation(const WGS84& origin) {
    double lat = origin.lat_deg * M_PI / 180.0;
    double lon = origin.lon_deg * M_PI / 180.0;
    double sl = std::sin(lat), cl = std::cos(lat);
    double sn = std::sin(lon), cn = std::cos(lon);

    Mat3d R;
    // East
    R(0,0) = -sn;       R(0,1) =  cn;       R(0,2) = 0.0;
    // North
    R(1,0) = -sl * cn;  R(1,1) = -sl * sn;  R(1,2) = cl;
    // Up
    R(2,0) =  cl * cn;  R(2,1) =  cl * sn;  R(2,2) = sl;

    return R;
}

// Convert an ECEF point to local ENU relative to an ECEF origin + rotation
Vec3 ecefToENU(const ECEF& point, const ECEF& origin, const Mat3d& R) {
    Vec3d delta(point.x - origin.x, point.y - origin.y, point.z - origin.z);
    Vec3d enu = R * delta;
    return Vec3(static_cast<float>(enu.x()),
                static_cast<float>(enu.y()),
                static_cast<float>(enu.z()));
}

// Convert local ENU back to ECEF
ECEF enuToECEF(const Vec3& enu, const ECEF& origin, const Mat3d& R) {
    Vec3d enu_d(enu.x(), enu.y(), enu.z());
    Vec3d delta = R.transpose() * enu_d;
    return {origin.x + delta.x(), origin.y + delta.y(), origin.z + delta.z()};
}

// Anchor: ties a local coordinate frame to a point on Earth
struct GeoAnchor {
    WGS84 wgs84;
    ECEF  ecef;
    Mat3d ecef_to_enu;  // rotation matrix

    static GeoAnchor fromWGS84(const WGS84& g) {
        GeoAnchor a;
        a.wgs84 = g;
        a.ecef = wgs84ToECEF(g);
        a.ecef_to_enu = ecefToENURotation(g);
        return a;
    }

    Vec3 toLocal(const ECEF& world_pt) const {
        return ecefToENU(world_pt, ecef, ecef_to_enu);
    }

    ECEF toGlobal(const Vec3& local_pt) const {
        return enuToECEF(local_pt, ecef, ecef_to_enu);
    }
};

// ════════════════════════════════════════════════════════════════════════════
// §2  GEOMETRY PRIMITIVES
// ════════════════════════════════════════════════════════════════════════════

struct AABB {
    Vec3 min;
    Vec3 max;

    Vec3 center() const { return (min + max) * 0.5f; }
    Vec3 extent() const { return (max - min) * 0.5f; }

    bool contains(const Vec3& p) const {
        return p.x() >= min.x() && p.x() <= max.x() &&
               p.y() >= min.y() && p.y() <= max.y() &&
               p.z() >= min.z() && p.z() <= max.z();
    }
};

struct BoundingBox {
    Vec3 center;
    Vec3 dimensions;
    Quat rotation;
    std::string label;

    Mat4 transform() const {
        Mat4 T = Mat4::Identity();
        T.block<3,3>(0,0) = rotation.toRotationMatrix();
        T.block<3,1>(0,3) = center;
        return T;
    }
};

struct Pose {
    Vec3 position = Vec3::Zero();
    Quat orientation = Quat::Identity();

    Mat4 matrix() const {
        Mat4 T = Mat4::Identity();
        T.block<3,3>(0,0) = orientation.toRotationMatrix();
        T.block<3,1>(0,3) = position;
        return T;
    }

    Mat4 viewMatrix() const {
        return matrix().inverse();
    }
};

// ════════════════════════════════════════════════════════════════════════════
// §3  OCTREE — SPATIAL INDEX
// ════════════════════════════════════════════════════════════════════════════

static uint64_t next_octree_id = 0;

struct OctreeNode;
std::unordered_map<uint64_t, OctreeNode*> octree_registry;  // global ID → node pointer

struct OctreeNode {
    AABB bounds;
    std::vector<Vec3> points;
    std::unique_ptr<OctreeNode> children[8];
    uint64_t node_id;

    Vec3 centroid = Vec3::Zero();
    size_t point_count = 0;

    bool is_leaf = true;
    int depth = 0;

    OctreeNode() : node_id(next_octree_id++) {
        octree_registry[node_id] = this;
    }

    ~OctreeNode() {
        octree_registry.erase(node_id);
    }

    OctreeNode(const OctreeNode&) = delete;
    OctreeNode& operator=(const OctreeNode&) = delete;
};

int childIndex(const OctreeNode& node, const Vec3& p) {
    Vec3 c = node.bounds.center();
    int idx = 0;
    if (p.x() >= c.x()) idx |= 1;
    if (p.y() >= c.y()) idx |= 2;
    if (p.z() >= c.z()) idx |= 4;
    return idx;
}

void updateCentroid(OctreeNode& node, const Vec3& p) {
    node.centroid =
        (node.centroid * node.point_count + p) /
        (node.point_count + 1);
    node.point_count++;
}

void insert(OctreeNode& node, const Vec3& point, int depth = 0) {
    updateCentroid(node, point);

    if (depth > 8) {
        node.points.push_back(point);
        return;
    }

    if (node.is_leaf && node.points.size() < 100) {
        node.points.push_back(point);
        return;
    }

    if (node.is_leaf) {
        node.is_leaf = false;

        Vec3 c = node.bounds.center();
        Vec3 bmin = node.bounds.min;
        Vec3 bmax = node.bounds.max;

        for (int i = 0; i < 8; ++i) {
            Vec3 new_min, new_max;
            new_min.x() = (i & 1) ? c.x() : bmin.x();
            new_max.x() = (i & 1) ? bmax.x() : c.x();
            new_min.y() = (i & 2) ? c.y() : bmin.y();
            new_max.y() = (i & 2) ? bmax.y() : c.y();
            new_min.z() = (i & 4) ? c.z() : bmin.z();
            new_max.z() = (i & 4) ? bmax.z() : c.z();

            node.children[i] = std::make_unique<OctreeNode>();
            node.children[i]->bounds = {new_min, new_max};
            node.children[i]->depth = depth + 1;
        }

        for (auto& p : node.points)
            insert(*node.children[childIndex(node, p)], p, depth + 1);

        node.points.clear();
    }

    insert(*node.children[childIndex(node, point)], point, depth + 1);
}

AABB computeAABB(const pcl::PointCloud<pcl::PointXYZ>& cloud) {
    pcl::PointXYZ pmin, pmax;
    pcl::getMinMax3D(cloud, pmin, pmax);
    return {Vec3(pmin.x, pmin.y, pmin.z), Vec3(pmax.x, pmax.y, pmax.z)};
}

void buildOctreeFromCloud(OctreeNode& root, const pcl::PointCloud<pcl::PointXYZ>& cloud) {
    if (cloud.empty()) return;
    root.bounds = computeAABB(cloud);
    for (auto& p : cloud.points)
        insert(root, Vec3(p.x, p.y, p.z));
}

// ════════════════════════════════════════════════════════════════════════════
// §4  FRUSTUM CULLING & LOD
// ════════════════════════════════════════════════════════════════════════════

struct Frustum {
    Eigen::Vector4f planes[6];
};

Frustum extractFrustum(const Mat4& m) {
    Frustum f;
    f.planes[0] = m.row(3) + m.row(0);
    f.planes[1] = m.row(3) - m.row(0);
    f.planes[2] = m.row(3) + m.row(1);
    f.planes[3] = m.row(3) - m.row(1);
    f.planes[4] = m.row(3) + m.row(2);
    f.planes[5] = m.row(3) - m.row(2);

    for (auto& p : f.planes)
        p /= p.head<3>().norm();

    return f;
}

bool intersects(const AABB& box, const Frustum& f) {
    for (int i = 0; i < 6; ++i) {
        Vec3 normal = f.planes[i].head<3>();
        float d = f.planes[i].w();
        Vec3 positive = box.min;
        if (normal.x() >= 0) positive.x() = box.max.x();
        if (normal.y() >= 0) positive.y() = box.max.y();
        if (normal.z() >= 0) positive.z() = box.max.z();
        if (normal.dot(positive) + d < 0)
            return false;
    }
    return true;
}

void queryVisible(const OctreeNode& node, const Frustum& f, std::vector<Vec3>& out) {
    if (!intersects(node.bounds, f)) return;
    if (node.is_leaf) {
        out.insert(out.end(), node.points.begin(), node.points.end());
        return;
    }
    for (int i = 0; i < 8; ++i)
        if (node.children[i])
            queryVisible(*node.children[i], f, out);
}

void queryLOD(const OctreeNode& node, const Frustum& f,
              const Vec3& camera_pos, std::vector<Vec3>& out, float lod_threshold) {
    if (!intersects(node.bounds, f)) return;

    Vec3 center = node.bounds.center();
    float distance = (camera_pos - center).norm();
    float size = node.bounds.extent().norm();

    if ((size / distance) < lod_threshold || node.is_leaf) {
        if (node.point_count > 0)
            out.push_back(node.centroid);
        return;
    }

    for (int i = 0; i < 8; ++i)
        if (node.children[i])
            queryLOD(*node.children[i], f, camera_pos, out, lod_threshold);
}

void collectNodeIDs(const OctreeNode& node, const Frustum& f,
                    std::unordered_set<uint64_t>& ids) {
    if (!intersects(node.bounds, f)) return;
    ids.insert(node.node_id);
    if (!node.is_leaf)
        for (int i = 0; i < 8; ++i)
            if (node.children[i])
                collectNodeIDs(*node.children[i], f, ids);
}

std::vector<uint16_t> quantize(const OctreeNode& node) {
    std::vector<uint16_t> out;
    Vec3 range = node.bounds.max - node.bounds.min;
    for (auto& p : node.points) {
        Vec3 n = (p - node.bounds.min).cwiseQuotient(range);
        out.push_back(static_cast<uint16_t>(n.x() * 65535));
        out.push_back(static_cast<uint16_t>(n.y() * 65535));
        out.push_back(static_cast<uint16_t>(n.z() * 65535));
    }
    return out;
}

// ════════════════════════════════════════════════════════════════════════════
// §4b CHUNKED LOD STREAMING
// ════════════════════════════════════════════════════════════════════════════

// Each octree node is a "chunk". Clients fetch chunks on demand.
// Distance from camera determines the octree depth at which we stop —
// close = deeper = more points, far = shallower = fewer points (centroid only).

// LOD band: maps distance ranges to maximum octree depth
struct LODBand {
    float max_distance;   // up to this distance from camera...
    int   max_depth;      // ...traverse to this octree depth
};

// Default bands — tunable per client or globally
// depth 8 = leaf (full res), depth 0 = root centroid only
static const std::vector<LODBand> DEFAULT_LOD_BANDS = {
    {   5.0f,  8 },   // 0–5m:     full resolution
    {  15.0f,  6 },   // 5–15m:    1/4 resolution
    {  40.0f,  4 },   // 15–40m:   1/16 resolution
    { 100.0f,  2 },   // 40–100m:  1/64 resolution
    { 1e9f,    1 },   // 100m+:    root children centroids
};

int depthForDistance(float distance, const std::vector<LODBand>& bands = DEFAULT_LOD_BANDS) {
    for (auto& band : bands)
        if (distance <= band.max_distance)
            return band.max_depth;
    return 0;
}

// Descriptor sent to clients in the manifest — tells them what chunks exist
// and at what LOD, without sending actual point data
struct ChunkDescriptor {
    uint64_t chunk_id;
    int      depth;
    int      target_depth;    // the LOD depth this chunk should be viewed at
    uint32_t point_count;
    AABB     bounds;
    bool     is_leaf;

    json toJson() const {
        return {
            {"id", chunk_id},
            {"depth", depth},
            {"target_depth", target_depth},
            {"point_count", point_count},
            {"bounds", {
                {"min", {bounds.min.x(), bounds.min.y(), bounds.min.z()}},
                {"max", {bounds.max.x(), bounds.max.y(), bounds.max.z()}}
            }},
            {"is_leaf", is_leaf}
        };
    }
};

// Walk the octree. At each node, decide:
//   - Is it visible (frustum test)?
//   - What depth should the client see based on distance?
//   - If current depth >= target depth, emit this node as a chunk (stop descending)
//   - Otherwise, descend into children
void queryChunkedLOD(const OctreeNode& node,
                     const Frustum& frustum,
                     const Vec3& camera_pos,
                     const std::vector<LODBand>& bands,
                     std::vector<ChunkDescriptor>& manifest)
{
    if (!intersects(node.bounds, frustum))
        return;

    if (node.point_count == 0)
        return;

    float distance = (camera_pos - node.bounds.center()).norm();
    int target_depth = depthForDistance(distance, bands);

    // Stop descending: we've reached the target LOD depth, or it's a leaf
    if (node.depth >= target_depth || node.is_leaf) {
        ChunkDescriptor desc;
        desc.chunk_id     = node.node_id;
        desc.depth        = node.depth;
        desc.target_depth = target_depth;
        desc.point_count  = static_cast<uint32_t>(node.is_leaf ? node.points.size() : node.point_count);
        desc.bounds       = node.bounds;
        desc.is_leaf      = node.is_leaf;
        manifest.push_back(desc);
        return;
    }

    // Descend into children for higher detail
    for (int i = 0; i < 8; ++i)
        if (node.children[i])
            queryChunkedLOD(*node.children[i], frustum, camera_pos, bands, manifest);
}

// Collect the actual points for a chunk.
// If the chunk is a leaf, return its points directly.
// If it's an internal node being served as a low-LOD chunk,
// collect centroids from its subtree down to a certain depth.
void collectChunkPoints(const OctreeNode& node,
                        int remaining_depth,
                        std::vector<Vec3>& out)
{
    if (node.is_leaf) {
        out.insert(out.end(), node.points.begin(), node.points.end());
        return;
    }

    // At LOD cutoff depth, emit the centroid instead of recursing
    if (remaining_depth <= 0) {
        if (node.point_count > 0)
            out.push_back(node.centroid);
        return;
    }

    for (int i = 0; i < 8; ++i)
        if (node.children[i])
            collectChunkPoints(*node.children[i], remaining_depth - 1, out);
}

// Get points for a specific chunk by ID, at the appropriate detail level
// detail_levels = how many levels below this node to descend (0 = centroid only)
std::vector<Vec3> getChunkPoints(uint64_t chunk_id, int detail_levels = 2) {
    std::vector<Vec3> out;
    auto it = octree_registry.find(chunk_id);
    if (it == octree_registry.end())
        return out;

    const OctreeNode* node = it->second;
    collectChunkPoints(*node, detail_levels, out);
    return out;
}

// Quantized chunk: AABB + uint16 relative positions (50% size savings)
struct QuantizedChunk {
    uint64_t chunk_id;
    AABB bounds;
    std::vector<uint16_t> quantized_xyz;  // interleaved [qx,qy,qz, qx,qy,qz, ...]
    uint32_t point_count;
};

QuantizedChunk quantizeChunk(uint64_t chunk_id, const std::vector<Vec3>& points) {
    QuantizedChunk qc;
    qc.chunk_id = chunk_id;
    qc.point_count = static_cast<uint32_t>(points.size());

    if (points.empty()) {
        qc.bounds = {{Vec3::Zero()}, {Vec3::Zero()}};
        return qc;
    }

    // Compute tight AABB for these points
    Vec3 bmin = points[0], bmax = points[0];
    for (size_t i = 1; i < points.size(); ++i) {
        bmin = bmin.cwiseMin(points[i]);
        bmax = bmax.cwiseMax(points[i]);
    }
    qc.bounds = {bmin, bmax};

    Vec3 range = bmax - bmin;
    // Avoid division by zero for flat dimensions
    for (int d = 0; d < 3; ++d)
        if (range[d] < 1e-7f) range[d] = 1.0f;

    qc.quantized_xyz.reserve(points.size() * 3);
    for (auto& p : points) {
        Vec3 n = (p - bmin).cwiseQuotient(range);
        qc.quantized_xyz.push_back(static_cast<uint16_t>(std::min(n.x(), 1.0f) * 65535));
        qc.quantized_xyz.push_back(static_cast<uint16_t>(std::min(n.y(), 1.0f) * 65535));
        qc.quantized_xyz.push_back(static_cast<uint16_t>(std::min(n.z(), 1.0f) * 65535));
    }

    return qc;
}

// ════════════════════════════════════════════════════════════════════════════
// §5  SLAM STRUCTURES
// ════════════════════════════════════════════════════════════════════════════

struct MapUpdate {
    std::vector<Vec3> new_points;
    Mat4 sensor_pose;
    uint64_t timestamp;
};

struct Frame {
    uint64_t id;
    std::vector<Vec3> local_points;
    Eigen::Isometry3f pose;

    Vec3 worldPoint(size_t i) const { return pose * local_points[i]; }
};

struct Edge {
    uint64_t from;
    uint64_t to;
    Eigen::Isometry3f relative_transform;
};

struct NodeEntry {
    uint64_t frame_id;
    uint32_t point_index;
};

struct SLAMNodeState {
    uint64_t node_id;
    std::unordered_map<uint64_t, Frame> frames;
    Eigen::Isometry3f global_transform;
};

struct InterNodeEdge {
    uint64_t node_a;
    uint64_t frame_a;
    uint64_t node_b;
    uint64_t frame_b;
    Eigen::Isometry3f relative_transform;
};

// ════════════════════════════════════════════════════════════════════════════
// §6  IAM — IDENTITY & ACCESS MANAGEMENT (DATA MODEL)
// ════════════════════════════════════════════════════════════════════════════

enum class ScopeLevel : uint8_t {
    GLOBAL   = 0,
    COUNTRY  = 1,
    STATE    = 2,
    CITY     = 3,
    SITE     = 4,
    BUILDING = 5,
    FLOOR    = 6,
    ZONE     = 7
};

struct Scope {
    ScopeLevel level;
    std::string entity_id;  // UUID of the entity at this level ("*" = all at level)

    bool contains(const Scope& child) const {
        if (level == ScopeLevel::GLOBAL) return true;
        if (static_cast<uint8_t>(level) > static_cast<uint8_t>(child.level)) return false;
        if (level == child.level) return entity_id == child.entity_id || entity_id == "*";
        return true;  // broader level always contains narrower (hierarchy enforced by lookup)
    }
};

enum class Role : uint8_t {
    ADMIN,
    OPERATOR,
    VIEWER,
    SENSOR_NODE
};

struct Permission {
    Role role;
    Scope scope;
};

struct Identity {
    std::string id;
    std::string name;
    std::vector<Permission> permissions;

    // Hierarchy path: for a zone, this is [country_id, state_id, city_id, site_id, building_id, floor_id, zone_id]
    // The caller provides the ancestry chain of the target resource
    bool hasAccess(Role required_role, const std::vector<std::pair<ScopeLevel, std::string>>& ancestry) const {
        for (auto& perm : permissions) {
            if (static_cast<uint8_t>(perm.role) > static_cast<uint8_t>(required_role))
                continue;  // role too weak (ADMIN=0 is strongest)

            if (perm.scope.level == ScopeLevel::GLOBAL)
                return true;

            for (auto& [level, eid] : ancestry) {
                if (perm.scope.level == level &&
                    (perm.scope.entity_id == eid || perm.scope.entity_id == "*"))
                    return true;
            }
        }
        return false;
    }
};

// Placeholder: extract identity from request header (e.g. X-Identity-Id)
// In production this would validate a JWT; here we just look up by ID
std::unordered_map<std::string, Identity> identity_store;

const Identity* getIdentity(const crow::request& req) {
    auto it = req.headers.find("X-Identity-Id");
    if (it == req.headers.end()) return nullptr;
    auto found = identity_store.find(it->second);
    if (found == identity_store.end()) return nullptr;
    return &found->second;
}

// ════════════════════════════════════════════════════════════════════════════
// §7  SENSOR MODEL
// ════════════════════════════════════════════════════════════════════════════

enum class SensorType : uint8_t {
    CAMERA,
    LIDAR,
    RADAR,
    TEMPERATURE,
    PRESSURE,
    AIRFLOW,
    HUMIDITY,
    CO2,
    OCCUPANCY
};

struct Sensor {
    std::string id;
    SensorType type;
    Pose pose;                   // position/orientation in local (floor) coords
    float view_degrees = 0.0f;   // FOV for directional sensors
    float view_range = 0.0f;     // max range

    std::string euid;   // Open Thread id
    std::string ip;     // ipv6
    std::string pskd;   // Open Thread pskd

    // Attachment
    std::string building_id;
    std::string floor_id;
    std::string zone_id;
};

struct SensorReading {
    std::string sensor_id;
    uint64_t timestamp;    // epoch ms
    double value;          // scalar reading
    Vec3 position;         // where the reading was taken (local coords)
    std::string unit;      // "°C", "Pa", "m/s", "ppm", "%"
};

// ════════════════════════════════════════════════════════════════════════════
// §8  BIM / BUILDING MODEL
// ════════════════════════════════════════════════════════════════════════════

// ── Infrastructure elements ────────────────────────────────────────────────

enum class OpeningType : uint8_t {
    DOOR,
    WINDOW,
    VENT_GRILLE,
    ACCESS_PANEL
};

struct Wall {
    std::string id;
    Vec3 start;       // in floor-local ENU coords
    Vec3 end;
    float height;
    float thickness;
};

struct Opening {
    std::string id;
    std::string wall_id;   // which wall this opening is in
    OpeningType type;
    Vec3 position;         // center of opening in floor-local coords
    Vec3 dimensions;       // width, height, depth
};

struct DuctSegment {
    std::string id;
    Vec3 start;
    Vec3 end;
    float diameter;
    std::string next_segment_id;   // linked list of duct path
    std::string prev_segment_id;
};

struct DuctNetwork {
    std::string id;
    std::string label;     // e.g. "Supply Air Zone 3", "Return Air Main"
    std::vector<DuctSegment> segments;

    // Terminals: where ducts connect to zone grilles
    std::vector<std::string> terminal_opening_ids;
};

struct ElevatorShaft {
    std::string id;
    Vec3 position;                    // center in building-local coords (x,y)
    Vec3 dimensions;                  // shaft cross-section + total height
    std::vector<std::string> floor_ids;  // floors served
};

struct StairwellSegment {
    std::string id;
    std::string from_floor_id;
    std::string to_floor_id;
    Vec3 position;
    Vec3 dimensions;
};

// ── Zone ───────────────────────────────────────────────────────────────────

struct Zone {
    std::string id;
    std::string label;
    std::vector<Vec2> boundary;   // 2D polygon in floor-local coords
    float floor_z = 0.0f;         // z offset within the floor
    float ceiling_height = 3.0f;

    std::vector<std::string> sensor_ids;
    std::vector<std::string> opening_ids;     // vents/doors in this zone
    std::vector<std::string> duct_network_ids;
};

// ── Floor ──────────────────────────────────────────────────────────────────

struct Floor {
    std::string id;
    std::string label;       // "Ground", "B1", "Level 3"
    float elevation;         // meters above building origin
    float height;            // floor-to-floor height

    std::vector<Wall> walls;
    std::vector<Opening> openings;
    std::unordered_map<std::string, Zone> zones;
    std::vector<DuctNetwork> duct_networks;

    // Point cloud overlay — independent of layout
    pcl::PointCloud<pcl::PointXYZ>::Ptr cloud;
    OctreeNode octree;
    bool has_cloud = false;

    Floor() {
        cloud.reset(new pcl::PointCloud<pcl::PointXYZ>);
    }

    void buildOctree() {
        if (cloud->empty()) return;
        octree.bounds = computeAABB(*cloud);
        for (auto& p : cloud->points)
            insert(octree, Vec3(p.x, p.y, p.z));
        has_cloud = true;
    }
};

// ── Building ───────────────────────────────────────────────────────────────

struct Building {
    std::string id;
    std::string name;
    GeoAnchor anchor;   // ties local coords to Earth

    std::unordered_map<std::string, Floor> floors;
    std::vector<ElevatorShaft> elevators;
    std::vector<StairwellSegment> stairwells;
    std::unordered_map<std::string, Sensor> sensors;

    // BIM metadata
    std::string ifc_schema_version;   // e.g. "IFC4"
    std::string bim_source;           // origin file path or system

    Vec3 toLocal(const ECEF& world_pt) const { return anchor.toLocal(world_pt); }
    ECEF toGlobal(const Vec3& local_pt) const { return anchor.toGlobal(local_pt); }
};

// ════════════════════════════════════════════════════════════════════════════
// §9  ADMINISTRATIVE HIERARCHY
// ════════════════════════════════════════════════════════════════════════════

struct Site {
    std::string id;
    std::string name;
    GeoAnchor anchor;
    std::unordered_map<std::string, Building> buildings;
};

struct City {
    std::string id;
    std::string name;
    WGS84 center;
    std::unordered_map<std::string, Site> sites;
};

struct AdminState {
    std::string id;
    std::string name;
    std::unordered_map<std::string, City> cities;
};

struct Country {
    std::string id;
    std::string name;
    std::string iso_code;  // ISO 3166-1 alpha-2
    std::unordered_map<std::string, AdminState> states;
};

// ════════════════════════════════════════════════════════════════════════════
// §10  WORLD MODEL — TOP-LEVEL STATE
// ════════════════════════════════════════════════════════════════════════════

class WorldModel {
public:
    std::unordered_map<std::string, Country> countries;

    // SLAM state (global, cross-building)
    std::unordered_map<uint64_t, SLAMNodeState> slam_nodes;
    std::vector<InterNodeEdge> inter_node_edges;
    std::vector<MapUpdate> update_log;

    // Global point cloud (can exist without any buildings)
    pcl::PointCloud<pcl::PointXYZ>::Ptr global_cloud;
    OctreeNode global_octree;
    bool has_global_cloud = false;

    // Sensor readings ring buffer
    std::vector<SensorReading> readings;

    std::vector<BoundingBox> boxes;
    Pose current_pose;

    // Default projection (90° FOV, 1:1, near=0.1, far=100)
    Mat4 projection;

    std::mutex mtx;

    WorldModel() {
        global_cloud.reset(new pcl::PointCloud<pcl::PointXYZ>);

        float fov = 90.0f * M_PI / 180.0f;
        float near = 0.1f;
        float far_plane = 100.0f;
        float f = 1.0f / std::tan(fov / 2.0f);

        projection = Mat4::Zero();
        projection(0,0) = f;
        projection(1,1) = f;
        projection(2,2) = (far_plane + near) / (near - far_plane);
        projection(2,3) = (2.0f * far_plane * near) / (near - far_plane);
        projection(3,2) = -1.0f;
    }

    void buildGlobalOctree() {
        if (global_cloud->empty()) return;
        global_octree.bounds = computeAABB(*global_cloud);
        for (auto& p : global_cloud->points)
            insert(global_octree, Vec3(p.x, p.y, p.z));
        has_global_cloud = true;
    }

    // ── Lookup helpers ──────────────────────────────────────────────────

    Building* findBuilding(const std::string& building_id) {
        for (auto& [cid, country] : countries)
            for (auto& [sid, state] : country.states)
                for (auto& [ctid, city] : state.cities)
                    for (auto& [stid, site] : city.sites)
                        if (site.buildings.count(building_id))
                            return &site.buildings[building_id];
        return nullptr;
    }

    // Build ancestry chain for IAM checks
    std::vector<std::pair<ScopeLevel, std::string>>
    buildingAncestry(const std::string& building_id) {
        for (auto& [cid, country] : countries)
            for (auto& [sid, state] : country.states)
                for (auto& [ctid, city] : state.cities)
                    for (auto& [stid, site] : city.sites)
                        if (site.buildings.count(building_id))
                            return {
                                {ScopeLevel::COUNTRY, cid},
                                {ScopeLevel::STATE, sid},
                                {ScopeLevel::CITY, ctid},
                                {ScopeLevel::SITE, stid},
                                {ScopeLevel::BUILDING, building_id}
                            };
        return {};
    }

    std::vector<std::pair<ScopeLevel, std::string>>
    floorAncestry(const std::string& building_id, const std::string& floor_id) {
        auto chain = buildingAncestry(building_id);
        if (!chain.empty())
            chain.push_back({ScopeLevel::FLOOR, floor_id});
        return chain;
    }

    std::vector<std::pair<ScopeLevel, std::string>>
    zoneAncestry(const std::string& building_id, const std::string& floor_id,
                 const std::string& zone_id) {
        auto chain = floorAncestry(building_id, floor_id);
        if (!chain.empty())
            chain.push_back({ScopeLevel::ZONE, zone_id});
        return chain;
    }

    std::vector<std::pair<ScopeLevel, std::string>>
    cityAncestry(const std::string& city_id) {
        for (auto& [cid, country] : countries)
            for (auto& [sid, state] : country.states)
                if (state.cities.count(city_id))
                    return {
                        {ScopeLevel::COUNTRY, cid},
                        {ScopeLevel::STATE, sid},
                        {ScopeLevel::CITY, city_id}
                    };
        return {};
    }
};

WorldModel world;

// ════════════════════════════════════════════════════════════════════════════
// §11  PER-CONNECTION STATE — CHUNK CACHE
// ════════════════════════════════════════════════════════════════════════════

struct CachedChunkInfo {
    int depth;           // octree depth when this chunk was sent
    int target_depth;    // LOD target depth when sent
    uint32_t version;    // bumped when chunk data changes (live updates)
};

struct ConnectionState {
    // What chunks this client currently has cached
    std::unordered_map<uint64_t, CachedChunkInfo> cached_chunks;

    // LOD bands (can be customized per client based on device capability)
    std::vector<LODBand> lod_bands = DEFAULT_LOD_BANDS;

    // Target scope (which octree the client is viewing)
    std::string building_id;     // empty = global cloud
    std::string floor_id;        // empty = whole building

    // Budget: max chunks to send per frame
    uint32_t max_chunks_per_frame = 64;
};

std::unordered_map<crow::websocket::connection*, ConnectionState> connections;
std::mutex conn_mtx;

// Delta result from comparing current visibility against client cache
struct ChunkDelta {
    std::vector<ChunkDescriptor> add;       // new chunks client doesn't have
    std::vector<ChunkDescriptor> upgrade;   // chunks client has but at wrong LOD
    std::vector<uint64_t>        evict;     // chunks client should drop
};

ChunkDelta computeDelta(const std::vector<ChunkDescriptor>& manifest,
                        const std::unordered_map<uint64_t, CachedChunkInfo>& cache)
{
    ChunkDelta delta;
    std::unordered_set<uint64_t> visible_ids;

    for (auto& desc : manifest) {
        visible_ids.insert(desc.chunk_id);
        auto it = cache.find(desc.chunk_id);

        if (it == cache.end()) {
            // Client doesn't have this chunk at all
            delta.add.push_back(desc);
        } else if (it->second.target_depth != desc.target_depth) {
            // Client has it but at different LOD — needs re-fetch
            delta.upgrade.push_back(desc);
        }
    }

    // Find chunks the client has that are no longer visible
    for (auto& [id, info] : cache) {
        if (visible_ids.find(id) == visible_ids.end())
            delta.evict.push_back(id);
    }

    return delta;
}

// ════════════════════════════════════════════════════════════════════════════
// §12  BINARY PACKING
// ════════════════════════════════════════════════════════════════════════════

// Legacy: flat point buffer [uint32 count][float32 x,y,z ...]
std::string packPoints(const std::vector<Vec3>& pts) {
    uint32_t count = static_cast<uint32_t>(pts.size());
    std::string buf(4 + count * 12, '\0');
    std::memcpy(buf.data(), &count, 4);
    std::memcpy(buf.data() + 4, pts.data(), count * sizeof(Vec3));
    return buf;
}

// Binary message types for the chunked protocol
enum class ChunkMsgType : uint8_t {
    MANIFEST   = 0x01,   // server → client: JSON manifest of visible chunks
    CHUNK_DATA = 0x02,   // server → client: binary point data for one chunk
    CHUNK_Q16  = 0x03,   // server → client: quantized uint16 data for one chunk
    EVICT      = 0x04,   // server → client: list of chunk IDs to drop
    FETCH      = 0x10,   // client → server: request specific chunk IDs
    POSE       = 0x11,   // client → server: camera pose update
    CONFIG     = 0x12,   // client → server: set LOD bands / budget / scope
};

// Pack a single chunk as binary float32
// Format: [uint8 type=0x02][uint64 chunk_id][uint8 depth][uint32 count][float32 x,y,z ...]
std::string packChunk(uint64_t chunk_id, int depth, const std::vector<Vec3>& pts) {
    uint32_t count = static_cast<uint32_t>(pts.size());
    size_t header = 1 + 8 + 1 + 4;  // type + id + depth + count
    std::string buf(header + count * 12, '\0');

    uint8_t type = static_cast<uint8_t>(ChunkMsgType::CHUNK_DATA);
    uint8_t d = static_cast<uint8_t>(depth);
    size_t off = 0;

    std::memcpy(buf.data() + off, &type, 1);     off += 1;
    std::memcpy(buf.data() + off, &chunk_id, 8);  off += 8;
    std::memcpy(buf.data() + off, &d, 1);         off += 1;
    std::memcpy(buf.data() + off, &count, 4);      off += 4;
    std::memcpy(buf.data() + off, pts.data(), count * sizeof(Vec3));

    return buf;
}

// Pack a quantized chunk
// Format: [uint8 type=0x03][uint64 chunk_id][uint8 depth]
//         [float32 min_x,y,z][float32 max_x,y,z][uint32 count][uint16 qx,qy,qz ...]
std::string packChunkQuantized(const QuantizedChunk& qc, int depth) {
    size_t header = 1 + 8 + 1 + 24 + 4;  // type + id + depth + aabb(6 floats) + count
    std::string buf(header + qc.point_count * 6, '\0');

    uint8_t type = static_cast<uint8_t>(ChunkMsgType::CHUNK_Q16);
    uint8_t d = static_cast<uint8_t>(depth);
    size_t off = 0;

    std::memcpy(buf.data() + off, &type, 1);                  off += 1;
    std::memcpy(buf.data() + off, &qc.chunk_id, 8);           off += 8;
    std::memcpy(buf.data() + off, &d, 1);                     off += 1;
    std::memcpy(buf.data() + off, qc.bounds.min.data(), 12);  off += 12;
    std::memcpy(buf.data() + off, qc.bounds.max.data(), 12);  off += 12;
    std::memcpy(buf.data() + off, &qc.point_count, 4);        off += 4;
    std::memcpy(buf.data() + off, qc.quantized_xyz.data(), qc.point_count * 6);

    return buf;
}

// ════════════════════════════════════════════════════════════════════════════
// §13  JSON SERIALIZATION HELPERS
// ════════════════════════════════════════════════════════════════════════════

json wallToJson(const Wall& w) {
    return {{"id", w.id},
            {"start", {w.start.x(), w.start.y(), w.start.z()}},
            {"end", {w.end.x(), w.end.y(), w.end.z()}},
            {"height", w.height}, {"thickness", w.thickness}};
}

json openingToJson(const Opening& o) {
    return {{"id", o.id}, {"wall_id", o.wall_id},
            {"type", static_cast<int>(o.type)},
            {"position", {o.position.x(), o.position.y(), o.position.z()}},
            {"dimensions", {o.dimensions.x(), o.dimensions.y(), o.dimensions.z()}}};
}

json ductSegmentToJson(const DuctSegment& d) {
    return {{"id", d.id},
            {"start", {d.start.x(), d.start.y(), d.start.z()}},
            {"end", {d.end.x(), d.end.y(), d.end.z()}},
            {"diameter", d.diameter},
            {"next", d.next_segment_id}, {"prev", d.prev_segment_id}};
}

json ductNetworkToJson(const DuctNetwork& dn) {
    json segs = json::array();
    for (auto& s : dn.segments) segs.push_back(ductSegmentToJson(s));
    return {{"id", dn.id}, {"label", dn.label}, {"segments", segs},
            {"terminals", dn.terminal_opening_ids}};
}

json zoneToJson(const Zone& z) {
    json boundary = json::array();
    for (auto& p : z.boundary) boundary.push_back({p.x(), p.y()});
    return {{"id", z.id}, {"label", z.label}, {"boundary", boundary},
            {"floor_z", z.floor_z}, {"ceiling_height", z.ceiling_height},
            {"sensor_ids", z.sensor_ids}, {"opening_ids", z.opening_ids},
            {"duct_network_ids", z.duct_network_ids}};
}

json floorToJson(const Floor& f) {
    json walls_j = json::array();
    for (auto& w : f.walls) walls_j.push_back(wallToJson(w));
    json openings_j = json::array();
    for (auto& o : f.openings) openings_j.push_back(openingToJson(o));
    json zones_j = json::object();
    for (auto& [zid, z] : f.zones) zones_j[zid] = zoneToJson(z);
    json ducts_j = json::array();
    for (auto& d : f.duct_networks) ducts_j.push_back(ductNetworkToJson(d));

    return {{"id", f.id}, {"label", f.label},
            {"elevation", f.elevation}, {"height", f.height},
            {"walls", walls_j}, {"openings", openings_j},
            {"zones", zones_j}, {"duct_networks", ducts_j},
            {"has_cloud", f.has_cloud}};
}

json elevatorToJson(const ElevatorShaft& e) {
    return {{"id", e.id},
            {"position", {e.position.x(), e.position.y(), e.position.z()}},
            {"dimensions", {e.dimensions.x(), e.dimensions.y(), e.dimensions.z()}},
            {"floors", e.floor_ids}};
}

json sensorToJson(const Sensor& s) {
    return {{"id", s.id}, {"type", static_cast<int>(s.type)},
            {"position", {s.pose.position.x(), s.pose.position.y(), s.pose.position.z()}},
            {"building_id", s.building_id}, {"floor_id", s.floor_id},
            {"zone_id", s.zone_id},
            {"view_degrees", s.view_degrees}, {"view_range", s.view_range}};
}

json buildingToJson(const Building& b) {
    json floors_j = json::object();
    for (auto& [fid, f] : b.floors) floors_j[fid] = floorToJson(f);
    json elevators_j = json::array();
    for (auto& e : b.elevators) elevators_j.push_back(elevatorToJson(e));
    json sensors_j = json::object();
    for (auto& [sid, s] : b.sensors) sensors_j[sid] = sensorToJson(s);

    return {{"id", b.id}, {"name", b.name},
            {"anchor", {{"lat", b.anchor.wgs84.lat_deg},
                        {"lon", b.anchor.wgs84.lon_deg},
                        {"alt", b.anchor.wgs84.alt_m}}},
            {"floors", floors_j}, {"elevators", elevators_j},
            {"sensors", sensors_j},
            {"ifc_schema", b.ifc_schema_version},
            {"bim_source", b.bim_source}};
}

// ── JSON deserialization helpers ────────────────────────────────────────────

Vec3 vec3FromJson(const json& j) {
    return Vec3(j[0].get<float>(), j[1].get<float>(), j[2].get<float>());
}

Vec2 vec2FromJson(const json& j) {
    return Vec2(j[0].get<float>(), j[1].get<float>());
}

Wall wallFromJson(const json& j) {
    Wall w;
    w.id = j["id"];
    w.start = vec3FromJson(j["start"]);
    w.end = vec3FromJson(j["end"]);
    w.height = j["height"];
    w.thickness = j["thickness"];
    return w;
}

Opening openingFromJson(const json& j) {
    Opening o;
    o.id = j["id"];
    o.wall_id = j["wall_id"];
    o.type = static_cast<OpeningType>(j["type"].get<int>());
    o.position = vec3FromJson(j["position"]);
    o.dimensions = vec3FromJson(j["dimensions"]);
    return o;
}

DuctSegment ductSegmentFromJson(const json& j) {
    DuctSegment d;
    d.id = j["id"];
    d.start = vec3FromJson(j["start"]);
    d.end = vec3FromJson(j["end"]);
    d.diameter = j["diameter"];
    d.next_segment_id = j.value("next", "");
    d.prev_segment_id = j.value("prev", "");
    return d;
}

// ════════════════════════════════════════════════════════════════════════════
// §14  OPENSTREETMAP — BASE LAYER
// ════════════════════════════════════════════════════════════════════════════
//
// OSM provides the geographic base layer: roads, building outlines, land use,
// POIs, waterways. Data is fetched per bounding box via the Overpass API and
// cached as tiles. Building footprints from OSM can be "linked" to our
// detailed Building models — when a link exists, the detailed BIM data
// overlays onto the OSM outline. Data is additive/progressive: the map is
// always there, then buildings appear, then floors, stores, vents, sensor
// data, and people movement overlay as they become available.
//
// Hierarchy of progressive detail:
//   L0: OSM base map (roads, outlines, land use, water, POIs)
//   L1: Building outlines (extruded from OSM height tags or default 10m)
//   L2: Linked building with floor plans (from BIM)
//   L3: Zones/stores within floors
//   L4: Infrastructure (ducts, elevators, vents)
//   L5: Sensor placements and live readings
//   L6: Movement/occupancy heatmaps from sensor data

// ── OSM element types ────────────────────────────────────────────────────

enum class OSMElementType : uint8_t {
    NODE,
    WAY,
    RELATION
};

enum class OSMFeatureType : uint8_t {
    BUILDING,
    ROAD,
    FOOTPATH,
    WATERWAY,
    LANDUSE,
    NATURAL,
    AMENITY,
    SHOP,
    LEISURE,
    PARKING,
    RAIL,
    UNKNOWN
};

OSMFeatureType classifyTags(const std::unordered_map<std::string, std::string>& tags) {
    if (tags.count("building"))  return OSMFeatureType::BUILDING;
    if (tags.count("highway")) {
        auto& v = tags.at("highway");
        if (v == "footway" || v == "path" || v == "pedestrian" || v == "cycleway")
            return OSMFeatureType::FOOTPATH;
        return OSMFeatureType::ROAD;
    }
    if (tags.count("waterway"))  return OSMFeatureType::WATERWAY;
    if (tags.count("landuse"))   return OSMFeatureType::LANDUSE;
    if (tags.count("natural"))   return OSMFeatureType::NATURAL;
    if (tags.count("amenity"))   return OSMFeatureType::AMENITY;
    if (tags.count("shop"))      return OSMFeatureType::SHOP;
    if (tags.count("leisure"))   return OSMFeatureType::LEISURE;
    if (tags.count("parking") || (tags.count("amenity") && tags.at("amenity") == "parking"))
        return OSMFeatureType::PARKING;
    if (tags.count("railway"))   return OSMFeatureType::RAIL;
    return OSMFeatureType::UNKNOWN;
}

struct OSMNode {
    int64_t id;
    double lat, lon;
    std::unordered_map<std::string, std::string> tags;

    // Projected ENU position relative to tile anchor
    Vec3 enu{0, 0, 0};
};

struct OSMWay {
    int64_t id;
    std::vector<int64_t> node_refs;   // ordered list of node IDs
    std::unordered_map<std::string, std::string> tags;
    OSMFeatureType feature = OSMFeatureType::UNKNOWN;

    // For buildings: extracted height
    float height = 10.0f;         // default building height
    float min_height = 0.0f;      // for building:part
    int levels = 0;

    // Link to our detailed Building model (empty = no link, just OSM outline)
    std::string linked_building_id;

    void extractBuildingInfo() {
        if (tags.count("height")) {
            try { height = std::stof(tags.at("height")); } catch (...) {}
        } else if (tags.count("building:levels")) {
            try {
                levels = std::stoi(tags.at("building:levels"));
                height = levels * 3.0f;  // ~3m per level
            } catch (...) {}
        }
        if (tags.count("min_height")) {
            try { min_height = std::stof(tags.at("min_height")); } catch (...) {}
        } else if (tags.count("building:min_level")) {
            try {
                int ml = std::stoi(tags.at("building:min_level"));
                min_height = ml * 3.0f;
            } catch (...) {}
        }
    }
};

struct OSMRelation {
    int64_t id;
    std::unordered_map<std::string, std::string> tags;
    struct Member {
        OSMElementType type;
        int64_t ref;
        std::string role;  // "outer", "inner", etc.
    };
    std::vector<Member> members;
    OSMFeatureType feature = OSMFeatureType::UNKNOWN;
};

// ── OSM Tile — a cached region of the map ─────────────────────────────

struct OSMBBox {
    double south, west, north, east;

    bool contains(double lat, double lon) const {
        return lat >= south && lat <= north && lon >= west && lon <= east;
    }

    WGS84 center() const {
        return {(south + north) / 2.0, (west + east) / 2.0, 0.0};
    }

    std::string toOverpassBBox() const {
        // Overpass format: (south,west,north,east)
        std::ostringstream ss;
        ss << std::fixed << south << "," << west << "," << north << "," << east;
        return ss.str();
    }
};

struct OSMTile {
    std::string id;          // e.g. "tile_37.7749_-122.4194"
    OSMBBox bbox;
    GeoAnchor anchor;        // ENU origin at tile center

    std::unordered_map<int64_t, OSMNode> nodes;
    std::unordered_map<int64_t, OSMWay> ways;
    std::unordered_map<int64_t, OSMRelation> relations;

    uint64_t fetched_at = 0;  // epoch ms when this tile was fetched
    bool loaded = false;

    // Project all nodes to ENU relative to tile anchor
    void projectToENU() {
        for (auto& [nid, node] : nodes) {
            WGS84 g{node.lat, node.lon, 0.0};
            ECEF e = wgs84ToECEF(g);
            node.enu = anchor.toLocal(e);
        }
    }

    // Get ENU polygon for a way (2D footprint, z=0)
    std::vector<Vec3> wayPolygon(const OSMWay& way) const {
        std::vector<Vec3> poly;
        poly.reserve(way.node_refs.size());
        for (auto nid : way.node_refs) {
            auto it = nodes.find(nid);
            if (it != nodes.end())
                poly.push_back(it->second.enu);
        }
        return poly;
    }

    // Extrude a building footprint polygon into 3D triangles (walls + roof)
    // Returns vertices as [x,y,z, x,y,z, ...] for triangle list
    std::vector<float> extrudeBuilding(const OSMWay& way) const {
        std::vector<float> verts;
        auto poly = wayPolygon(way);
        if (poly.size() < 3) return verts;

        float base = way.min_height;
        float top = way.height;

        // Walls: each edge of polygon becomes a quad (2 triangles)
        for (size_t i = 0; i < poly.size(); ++i) {
            size_t j = (i + 1) % poly.size();
            Vec3& a = poly[i];
            Vec3& b = poly[j];

            // Bottom-left, bottom-right, top-right
            Vec3 bl(a.x(), a.y(), base);
            Vec3 br(b.x(), b.y(), base);
            Vec3 tl(a.x(), a.y(), top);
            Vec3 tr(b.x(), b.y(), top);

            // Triangle 1: bl, br, tr
            verts.insert(verts.end(), {bl.x(), bl.y(), bl.z()});
            verts.insert(verts.end(), {br.x(), br.y(), br.z()});
            verts.insert(verts.end(), {tr.x(), tr.y(), tr.z()});
            // Triangle 2: bl, tr, tl
            verts.insert(verts.end(), {bl.x(), bl.y(), bl.z()});
            verts.insert(verts.end(), {tr.x(), tr.y(), tr.z()});
            verts.insert(verts.end(), {tl.x(), tl.y(), tl.z()});
        }

        // Roof: simple fan triangulation from first vertex
        for (size_t i = 1; i + 1 < poly.size(); ++i) {
            verts.insert(verts.end(), {poly[0].x(), poly[0].y(), top});
            verts.insert(verts.end(), {poly[i].x(), poly[i].y(), top});
            verts.insert(verts.end(), {poly[i+1].x(), poly[i+1].y(), top});
        }

        return verts;
    }
};

// ── Overpass API query builder ─────────────────────────────────────────

std::string buildOverpassQuery(const OSMBBox& bbox) {
    std::ostringstream q;
    q << "[out:json][timeout:30];("
      << "way[\"building\"](" << bbox.toOverpassBBox() << ");"
      << "way[\"highway\"]("  << bbox.toOverpassBBox() << ");"
      << "way[\"waterway\"](" << bbox.toOverpassBBox() << ");"
      << "way[\"landuse\"]("  << bbox.toOverpassBBox() << ");"
      << "way[\"natural\"]("  << bbox.toOverpassBBox() << ");"
      << "way[\"amenity\"]("  << bbox.toOverpassBBox() << ");"
      << "way[\"leisure\"]("  << bbox.toOverpassBBox() << ");"
      << "way[\"railway\"]("  << bbox.toOverpassBBox() << ");"
      << "node[\"amenity\"](" << bbox.toOverpassBBox() << ");"
      << "node[\"shop\"]("    << bbox.toOverpassBBox() << ");"
      << "relation[\"building\"](" << bbox.toOverpassBBox() << ");"
      << ");out body;>;out skel qt;";
    return q.str();
}

// Parse Overpass JSON response into an OSMTile
void parseOverpassResponse(const json& data, OSMTile& tile) {
    if (!data.contains("elements")) return;

    for (auto& elem : data["elements"]) {
        std::string type = elem["type"];

        if (type == "node") {
            OSMNode node;
            node.id = elem["id"].get<int64_t>();
            node.lat = elem["lat"].get<double>();
            node.lon = elem["lon"].get<double>();
            if (elem.contains("tags"))
                for (auto& [k, v] : elem["tags"].items())
                    node.tags[k] = v.get<std::string>();
            tile.nodes[node.id] = std::move(node);
        }
        else if (type == "way") {
            OSMWay way;
            way.id = elem["id"].get<int64_t>();
            if (elem.contains("nodes"))
                way.node_refs = elem["nodes"].get<std::vector<int64_t>>();
            if (elem.contains("tags"))
                for (auto& [k, v] : elem["tags"].items())
                    way.tags[k] = v.get<std::string>();
            way.feature = classifyTags(way.tags);
            if (way.feature == OSMFeatureType::BUILDING)
                way.extractBuildingInfo();
            tile.ways[way.id] = std::move(way);
        }
        else if (type == "relation") {
            OSMRelation rel;
            rel.id = elem["id"].get<int64_t>();
            if (elem.contains("tags"))
                for (auto& [k, v] : elem["tags"].items())
                    rel.tags[k] = v.get<std::string>();
            if (elem.contains("members")) {
                for (auto& m : elem["members"]) {
                    OSMRelation::Member mem;
                    std::string mt = m["type"];
                    if (mt == "node")      mem.type = OSMElementType::NODE;
                    else if (mt == "way")  mem.type = OSMElementType::WAY;
                    else                   mem.type = OSMElementType::RELATION;
                    mem.ref = m["ref"].get<int64_t>();
                    mem.role = m.value("role", "");
                    rel.members.push_back(std::move(mem));
                }
            }
            rel.feature = classifyTags(rel.tags);
            tile.relations[rel.id] = std::move(rel);
        }
    }
}

// ── OSM JSON serialization ───────────────────────────────────────────

json osmNodeToJson(const OSMNode& n) {
    json j = {{"id", n.id}, {"lat", n.lat}, {"lon", n.lon},
              {"enu", {n.enu.x(), n.enu.y(), n.enu.z()}}};
    if (!n.tags.empty()) j["tags"] = n.tags;
    return j;
}

json osmWayToJson(const OSMWay& w, const OSMTile& tile) {
    json j = {{"id", w.id}, {"feature", static_cast<int>(w.feature)},
              {"node_count", w.node_refs.size()}};
    if (!w.tags.empty()) j["tags"] = w.tags;
    if (w.feature == OSMFeatureType::BUILDING) {
        j["height"] = w.height;
        j["min_height"] = w.min_height;
        j["levels"] = w.levels;
        if (!w.linked_building_id.empty())
            j["linked_building"] = w.linked_building_id;
    }

    // Include ENU polygon coordinates
    json coords = json::array();
    for (auto nid : w.node_refs) {
        auto it = tile.nodes.find(nid);
        if (it != tile.nodes.end())
            coords.push_back({it->second.enu.x(), it->second.enu.y(), it->second.enu.z()});
    }
    j["coords"] = coords;
    return j;
}

// ── Progressive Detail Level ──────────────────────────────────────────
// Describes what data is available for a given location, used by clients
// to know what detail they can request.

enum class DetailLevel : uint8_t {
    L0_MAP       = 0,   // OSM base map loaded
    L1_OUTLINE   = 1,   // Building outlines with height extrusion
    L2_FLOORS    = 2,   // Building linked, floor plans available
    L3_ZONES     = 3,   // Zones/stores within floors
    L4_INFRA     = 4,   // Ducts, elevators, vents
    L5_SENSORS   = 5,   // Sensor placements + live data
    L6_MOVEMENT  = 6    // Occupancy + movement heatmaps
};

struct DataAvailability {
    DetailLevel max_detail = DetailLevel::L0_MAP;
    bool has_osm       = false;
    bool has_outline   = false;
    bool has_floors    = false;
    bool has_zones     = false;
    bool has_infra     = false;
    bool has_sensors   = false;
    bool has_movement  = false;

    json toJson() const {
        return {
            {"max_detail", static_cast<int>(max_detail)},
            {"layers", {
                {"osm", has_osm}, {"outline", has_outline},
                {"floors", has_floors}, {"zones", has_zones},
                {"infrastructure", has_infra}, {"sensors", has_sensors},
                {"movement", has_movement}
            }}
        };
    }
};

// Compute data availability for a building
DataAvailability computeAvailability(const Building& b, bool osm_linked) {
    DataAvailability da;
    if (osm_linked) {
        da.has_osm = true;
        da.has_outline = true;
        da.max_detail = DetailLevel::L1_OUTLINE;
    }
    if (!b.floors.empty()) {
        da.has_floors = true;
        da.max_detail = DetailLevel::L2_FLOORS;
        for (auto& [fid, f] : b.floors) {
            if (!f.zones.empty()) {
                da.has_zones = true;
                da.max_detail = DetailLevel::L3_ZONES;
            }
            if (!f.duct_networks.empty()) {
                da.has_infra = true;
                da.max_detail = DetailLevel::L4_INFRA;
            }
        }
    }
    if (!b.elevators.empty() || !b.stairwells.empty()) {
        da.has_infra = true;
        if (static_cast<uint8_t>(da.max_detail) < static_cast<uint8_t>(DetailLevel::L4_INFRA))
            da.max_detail = DetailLevel::L4_INFRA;
    }
    if (!b.sensors.empty()) {
        da.has_sensors = true;
        da.max_detail = DetailLevel::L5_SENSORS;
    }
    return da;
}

// ════════════════════════════════════════════════════════════════════════════
// §15  MOVEMENT & OCCUPANCY TRACKING
// ════════════════════════════════════════════════════════════════════════════
//
// Aggregates sensor readings (occupancy, camera detections) into spatial
// heatmaps. Each zone tracks recent occupancy counts, and a grid-based
// heatmap shows movement density over configurable time windows.

struct OccupancySnapshot {
    std::string zone_id;
    std::string floor_id;
    std::string building_id;
    uint64_t timestamp;
    int count;                // people count in zone
};

struct HeatmapCell {
    float x, y;              // center of cell in floor-local ENU
    float intensity;          // 0.0–1.0 normalized movement density
    int raw_count;            // total detections in this cell over window
};

struct MovementHeatmap {
    std::string building_id;
    std::string floor_id;
    float cell_size = 1.0f;   // meters per cell
    float origin_x, origin_y; // bottom-left corner
    int cols, rows;
    std::vector<int> grid;    // row-major hit counts
    uint64_t window_start;    // start of aggregation window (epoch ms)
    uint64_t window_end;

    void init(float ox, float oy, float width, float depth, float cs) {
        origin_x = ox;
        origin_y = oy;
        cell_size = cs;
        cols = static_cast<int>(std::ceil(width / cs));
        rows = static_cast<int>(std::ceil(depth / cs));
        grid.assign(cols * rows, 0);
    }

    void addDetection(float px, float py) {
        int cx = static_cast<int>((px - origin_x) / cell_size);
        int cy = static_cast<int>((py - origin_y) / cell_size);
        if (cx >= 0 && cx < cols && cy >= 0 && cy < rows)
            grid[cy * cols + cx]++;
    }

    std::vector<HeatmapCell> toCells() const {
        int max_count = 1;
        for (auto c : grid)
            if (c > max_count) max_count = c;

        std::vector<HeatmapCell> cells;
        for (int r = 0; r < rows; ++r) {
            for (int c = 0; c < cols; ++c) {
                int cnt = grid[r * cols + c];
                if (cnt > 0) {
                    cells.push_back({
                        origin_x + (c + 0.5f) * cell_size,
                        origin_y + (r + 0.5f) * cell_size,
                        static_cast<float>(cnt) / max_count,
                        cnt
                    });
                }
            }
        }
        return cells;
    }

    json toJson() const {
        auto cells = toCells();
        json j = {
            {"building_id", building_id}, {"floor_id", floor_id},
            {"cell_size", cell_size}, {"cols", cols}, {"rows", rows},
            {"origin", {origin_x, origin_y}},
            {"window", {{"start", window_start}, {"end", window_end}}},
            {"cells", json::array()}
        };
        for (auto& cell : cells)
            j["cells"].push_back({
                {"x", cell.x}, {"y", cell.y},
                {"intensity", cell.intensity}, {"count", cell.raw_count}
            });
        return j;
    }
};

// ── Global OSM state ──────────────────────────────────────────────────

struct OSMState {
    std::unordered_map<std::string, OSMTile> tiles;
    std::mutex mtx;

    // Track OSM way → Building linkages
    std::unordered_map<int64_t, std::string> osm_to_building;   // way_id → building_id
    std::unordered_map<std::string, int64_t> building_to_osm;   // building_id → way_id

    // Movement tracking
    std::deque<OccupancySnapshot> occupancy_history;
    std::unordered_map<std::string, MovementHeatmap> heatmaps;  // key: building_id:floor_id
    static constexpr size_t MAX_OCCUPANCY_HISTORY = 100000;

    void addOccupancy(OccupancySnapshot snap) {
        occupancy_history.push_back(std::move(snap));
        if (occupancy_history.size() > MAX_OCCUPANCY_HISTORY)
            occupancy_history.pop_front();
    }

    std::string heatmapKey(const std::string& bid, const std::string& fid) const {
        return bid + ":" + fid;
    }

    // Find which tile contains a lat/lon
    OSMTile* findTile(double lat, double lon) {
        for (auto& [tid, tile] : tiles)
            if (tile.bbox.contains(lat, lon))
                return &tile;
        return nullptr;
    }

    // Link an OSM building way to our Building model
    void linkBuilding(int64_t osm_way_id, const std::string& building_id) {
        osm_to_building[osm_way_id] = building_id;
        building_to_osm[building_id] = osm_way_id;

        // Update the way's linked_building_id in whichever tile owns it
        for (auto& [tid, tile] : tiles)
            if (tile.ways.count(osm_way_id))
                tile.ways[osm_way_id].linked_building_id = building_id;
    }
};

OSMState osm_state;

// ════════════════════════════════════════════════════════════════════════════
// §16  MAIN — ROUTES
// ════════════════════════════════════════════════════════════════════════════

int main() {
    crow::SimpleApp app;

    // Load global point cloud if available
    if (pcl::io::loadPCDFile("map.pcd", *world.global_cloud) == 0)
        world.buildGlobalOctree();

    // ── Existing routes (global scope) ──────────────────────────────────

    CROW_ROUTE(app, "/boxes")
    ([](){
        std::lock_guard<std::mutex> lock(world.mtx);
        json j = json::array();
        for (auto& b : world.boxes) {
            j.push_back({
                {"center", {b.center.x(), b.center.y(), b.center.z()}},
                {"dimensions", {b.dimensions.x(), b.dimensions.y(), b.dimensions.z()}},
                {"rotation", {b.rotation.x(), b.rotation.y(), b.rotation.z(), b.rotation.w()}},
                {"label", b.label}
            });
        }
        return crow::response{j.dump()};
    });

    CROW_ROUTE(app, "/cloud")
    ([](){
        std::lock_guard<std::mutex> lock(world.mtx);
        std::vector<float> data;
        data.reserve(world.global_cloud->size() * 3);
        for (auto& p : world.global_cloud->points) {
            data.push_back(p.x);
            data.push_back(p.y);
            data.push_back(p.z);
        }
        return crow::response(
            std::string(reinterpret_cast<char*>(data.data()),
                        data.size() * sizeof(float)));
    });

    CROW_ROUTE(app, "/submap").methods("POST"_method)
    ([](const crow::request& req){
        std::lock_guard<std::mutex> lock(world.mtx);
        auto j = json::parse(req.body);

        uint64_t node_id = j["node_id"];
        uint64_t frame_id = j["frame_id"];

        Frame frame;
        frame.id = frame_id;
        frame.pose = Eigen::Isometry3f::Identity();

        if (j.contains("pose")) {
            auto& p = j["pose"];
            frame.pose.translation() = Vec3(p["x"], p["y"], p["z"]);
            frame.pose.linear() = Quat(p["qw"], p["qx"], p["qy"], p["qz"]).toRotationMatrix();
        }

        if (j.contains("points")) {
            auto& pts = j["points"];
            frame.local_points.reserve(pts.size() / 3);
            for (size_t i = 0; i + 2 < pts.size(); i += 3) {
                Vec3 pt(pts[i], pts[i+1], pts[i+2]);
                frame.local_points.push_back(pt);
                if (world.has_global_cloud)
                    insert(world.global_octree, frame.pose * pt);
            }
        }

        world.slam_nodes[node_id].node_id = node_id;
        world.slam_nodes[node_id].frames[frame_id] = std::move(frame);

        return crow::response(200, "ok");
    });

    // ── Helper: resolve which octree a connection is viewing ────────────
    auto resolveOctree = [](ConnectionState& cs) -> OctreeNode* {
        if (cs.building_id.empty())
            return &world.global_octree;

        auto* b = world.findBuilding(cs.building_id);
        if (!b) return &world.global_octree;

        if (!cs.floor_id.empty() && b->floors.count(cs.floor_id))
            return &b->floors[cs.floor_id].octree;

        // No specific floor — could aggregate, for now return global
        return &world.global_octree;
    };

    // ── Helper: process a pose update and send manifest + priority chunks ──
    auto handlePoseUpdate = [&resolveOctree](crow::websocket::connection& conn,
                                              ConnectionState& cs,
                                              const Vec3& position,
                                              const Quat& orientation)
    {
        world.current_pose.position = position;
        world.current_pose.orientation = orientation;

        OctreeNode* octree = resolveOctree(cs);
        if (!octree) return;

        Mat4 view = world.current_pose.viewMatrix();
        Mat4 vp = world.projection * view;
        Frustum f = extractFrustum(vp);

        // Build manifest: which chunks should be visible at what LOD
        std::vector<ChunkDescriptor> manifest;
        queryChunkedLOD(*octree, f, position, cs.lod_bands, manifest);

        // Compute delta against client's cache
        ChunkDelta delta = computeDelta(manifest, cs.cached_chunks);

        // 1) Send eviction list
        if (!delta.evict.empty()) {
            json evict_msg = {{"type", "evict"}, {"chunks", delta.evict}};
            conn.send_text(evict_msg.dump());
            for (auto id : delta.evict)
                cs.cached_chunks.erase(id);
        }

        // 2) Send manifest (all visible chunk descriptors)
        json manifest_msg = {{"type", "manifest"}};
        json chunks_j = json::array();
        for (auto& desc : manifest)
            chunks_j.push_back(desc.toJson());
        manifest_msg["chunks"] = chunks_j;
        manifest_msg["add_count"] = delta.add.size();
        manifest_msg["upgrade_count"] = delta.upgrade.size();
        manifest_msg["evict_count"] = delta.evict.size();
        conn.send_text(manifest_msg.dump());

        // 3) Auto-send highest priority chunks (closest first, up to budget)
        //    Combine add + upgrade, sort by distance (closest first)
        std::vector<ChunkDescriptor> to_send;
        to_send.insert(to_send.end(), delta.add.begin(), delta.add.end());
        to_send.insert(to_send.end(), delta.upgrade.begin(), delta.upgrade.end());

        std::sort(to_send.begin(), to_send.end(),
            [&position](const ChunkDescriptor& a, const ChunkDescriptor& b) {
                float da = (position - a.bounds.center()).squaredNorm();
                float db = (position - b.bounds.center()).squaredNorm();
                return da < db;
            });

        uint32_t sent = 0;
        for (auto& desc : to_send) {
            if (sent >= cs.max_chunks_per_frame) break;

            // Determine detail: leaf nodes get full points,
            // internal nodes get sub-centroids to the depth differential
            int detail = desc.is_leaf ? 8 : std::max(1, desc.target_depth - desc.depth);
            std::vector<Vec3> pts = getChunkPoints(desc.chunk_id, detail);

            if (pts.empty()) continue;

            // Use quantized packing for distant chunks (target_depth <= 4)
            if (desc.target_depth <= 4 && pts.size() > 1) {
                QuantizedChunk qc = quantizeChunk(desc.chunk_id, pts);
                conn.send_binary(packChunkQuantized(qc, desc.depth));
            } else {
                conn.send_binary(packChunk(desc.chunk_id, desc.depth, pts));
            }

            cs.cached_chunks[desc.chunk_id] = {
                desc.depth, desc.target_depth, 0
            };
            ++sent;
        }
    };

    // ── WebSocket /ws — chunked streaming protocol ──────────────────────

    CROW_ROUTE(app, "/ws")
    .websocket()
    .onopen([](crow::websocket::connection& conn){
        std::lock_guard<std::mutex> lock(conn_mtx);
        connections[&conn] = ConnectionState{};
    })
    .onclose([](crow::websocket::connection& conn, const std::string&){
        std::lock_guard<std::mutex> lock(conn_mtx);
        connections.erase(&conn);
    })
    .onmessage([&handlePoseUpdate, &resolveOctree](
                  crow::websocket::connection& conn,
                  const std::string& msg, bool is_binary)
    {
        // Binary messages: first byte is message type
        if (is_binary && msg.size() >= 1) {
            auto type = static_cast<ChunkMsgType>(static_cast<uint8_t>(msg[0]));

            if (type == ChunkMsgType::FETCH && msg.size() >= 9) {
                // Client explicitly requests chunks: [0x10][uint32 count][uint64 id ...]
                std::lock_guard<std::mutex> lock(world.mtx);
                std::lock_guard<std::mutex> clock(conn_mtx);

                auto cit = connections.find(&conn);
                if (cit == connections.end()) return;

                uint32_t count;
                std::memcpy(&count, msg.data() + 1, 4);
                size_t expected = 5 + count * 8;
                if (msg.size() < expected) return;

                for (uint32_t i = 0; i < count; ++i) {
                    uint64_t chunk_id;
                    std::memcpy(&chunk_id, msg.data() + 5 + i * 8, 8);

                    auto reg_it = octree_registry.find(chunk_id);
                    if (reg_it == octree_registry.end()) continue;

                    const OctreeNode* node = reg_it->second;
                    float dist = (world.current_pose.position - node->bounds.center()).norm();
                    int target = depthForDistance(dist, cit->second.lod_bands);
                    int detail = node->is_leaf ? 8 : std::max(1, target - node->depth);

                    std::vector<Vec3> pts = getChunkPoints(chunk_id, detail);
                    if (pts.empty()) continue;

                    if (target <= 4 && pts.size() > 1) {
                        QuantizedChunk qc = quantizeChunk(chunk_id, pts);
                        conn.send_binary(packChunkQuantized(qc, node->depth));
                    } else {
                        conn.send_binary(packChunk(chunk_id, node->depth, pts));
                    }

                    cit->second.cached_chunks[chunk_id] = {
                        node->depth, target, 0
                    };
                }
            }
            return;
        }

        // Text messages: JSON
        std::lock_guard<std::mutex> lock(world.mtx);
        auto j = json::parse(msg, nullptr, false);
        if (j.is_discarded()) return;

        std::string type = j.value("type", "pose");

        if (type == "pose") {
            Vec3 pos(j["x"].get<float>(), j["y"].get<float>(), j["z"].get<float>());
            Quat ori(j["qw"].get<float>(), j["qx"].get<float>(),
                     j["qy"].get<float>(), j["qz"].get<float>());

            std::lock_guard<std::mutex> clock(conn_mtx);
            auto cit = connections.find(&conn);
            if (cit == connections.end()) return;

            handlePoseUpdate(conn, cit->second, pos, ori);
        }
        else if (type == "config") {
            std::lock_guard<std::mutex> clock(conn_mtx);
            auto cit = connections.find(&conn);
            if (cit == connections.end()) return;

            auto& cs = cit->second;

            if (j.contains("building_id"))
                cs.building_id = j["building_id"].get<std::string>();
            if (j.contains("floor_id"))
                cs.floor_id = j["floor_id"].get<std::string>();
            if (j.contains("max_chunks"))
                cs.max_chunks_per_frame = j["max_chunks"].get<uint32_t>();

            if (j.contains("lod_bands")) {
                cs.lod_bands.clear();
                for (auto& band : j["lod_bands"])
                    cs.lod_bands.push_back({band["distance"].get<float>(),
                                            band["depth"].get<int>()});
            }

            // Clear cache so next pose triggers full re-send
            cs.cached_chunks.clear();

            conn.send_text(json({{"type", "config_ack"}}).dump());
        }
        else if (type == "fetch") {
            // JSON fetch: {"type":"fetch","chunks":[id1,id2,...]}
            std::lock_guard<std::mutex> clock(conn_mtx);
            auto cit = connections.find(&conn);
            if (cit == connections.end()) return;

            for (auto& id_val : j["chunks"]) {
                uint64_t chunk_id = id_val.get<uint64_t>();
                auto reg_it = octree_registry.find(chunk_id);
                if (reg_it == octree_registry.end()) continue;

                const OctreeNode* node = reg_it->second;
                float dist = (world.current_pose.position - node->bounds.center()).norm();
                int target = depthForDistance(dist, cit->second.lod_bands);
                int detail = node->is_leaf ? 8 : std::max(1, target - node->depth);

                std::vector<Vec3> pts = getChunkPoints(chunk_id, detail);
                if (pts.empty()) continue;

                if (target <= 4 && pts.size() > 1) {
                    QuantizedChunk qc = quantizeChunk(chunk_id, pts);
                    conn.send_binary(packChunkQuantized(qc, node->depth));
                } else {
                    conn.send_binary(packChunk(chunk_id, node->depth, pts));
                }

                cit->second.cached_chunks[chunk_id] = {
                    node->depth, target, 0
                };
            }
        }
    });

    // ── Administrative hierarchy setup ──────────────────────────────────

    // POST /country
    CROW_ROUTE(app, "/country").methods("POST"_method)
    ([](const crow::request& req){
        std::lock_guard<std::mutex> lock(world.mtx);
        auto j = json::parse(req.body);

        Country c;
        c.id = j["id"];
        c.name = j["name"];
        c.iso_code = j.value("iso_code", "");
        world.countries[c.id] = std::move(c);

        return crow::response(201, "created");
    });

    // POST /country/<cid>/state
    CROW_ROUTE(app, "/country/<str>/state").methods("POST"_method)
    ([](const crow::request& req, const std::string& cid){
        std::lock_guard<std::mutex> lock(world.mtx);
        if (!world.countries.count(cid))
            return crow::response(404, "country not found");

        auto j = json::parse(req.body);
        AdminState s;
        s.id = j["id"];
        s.name = j["name"];
        world.countries[cid].states[s.id] = std::move(s);

        return crow::response(201, "created");
    });

    // POST /country/<cid>/state/<sid>/city
    CROW_ROUTE(app, "/country/<str>/state/<str>/city").methods("POST"_method)
    ([](const crow::request& req, const std::string& cid, const std::string& sid){
        std::lock_guard<std::mutex> lock(world.mtx);
        if (!world.countries.count(cid)) return crow::response(404, "country not found");
        if (!world.countries[cid].states.count(sid)) return crow::response(404, "state not found");

        auto j = json::parse(req.body);
        City city;
        city.id = j["id"];
        city.name = j["name"];
        if (j.contains("center")) {
            city.center.lat_deg = j["center"]["lat"];
            city.center.lon_deg = j["center"]["lon"];
            city.center.alt_m   = j["center"].value("alt", 0.0);
        }
        world.countries[cid].states[sid].cities[city.id] = std::move(city);

        return crow::response(201, "created");
    });

    // POST /city/<ctid>/site
    CROW_ROUTE(app, "/city/<str>/site").methods("POST"_method)
    ([](const crow::request& req, const std::string& ctid){
        std::lock_guard<std::mutex> lock(world.mtx);
        // Find city across all countries/states
        City* city_ptr = nullptr;
        for (auto& [cid, country] : world.countries)
            for (auto& [sid, state] : country.states)
                if (state.cities.count(ctid))
                    city_ptr = &state.cities[ctid];
        if (!city_ptr) return crow::response(404, "city not found");

        auto j = json::parse(req.body);
        Site site;
        site.id = j["id"];
        site.name = j["name"];
        if (j.contains("anchor")) {
            WGS84 g;
            g.lat_deg = j["anchor"]["lat"];
            g.lon_deg = j["anchor"]["lon"];
            g.alt_m   = j["anchor"].value("alt", 0.0);
            site.anchor = GeoAnchor::fromWGS84(g);
        }
        city_ptr->sites[site.id] = std::move(site);

        return crow::response(201, "created");
    });

    // ── Building management ─────────────────────────────────────────────

    // POST /site/<stid>/building — create building
    CROW_ROUTE(app, "/site/<str>/building").methods("POST"_method)
    ([](const crow::request& req, const std::string& stid){
        std::lock_guard<std::mutex> lock(world.mtx);

        Site* site_ptr = nullptr;
        for (auto& [cid, country] : world.countries)
            for (auto& [sid, state] : country.states)
                for (auto& [ctid, city] : state.cities)
                    if (city.sites.count(stid))
                        site_ptr = &city.sites[stid];
        if (!site_ptr) return crow::response(404, "site not found");

        auto j = json::parse(req.body);
        Building b;
        b.id = j["id"];
        b.name = j["name"];
        b.ifc_schema_version = j.value("ifc_schema", "IFC4");
        b.bim_source = j.value("bim_source", "");

        if (j.contains("anchor")) {
            WGS84 g;
            g.lat_deg = j["anchor"]["lat"];
            g.lon_deg = j["anchor"]["lon"];
            g.alt_m   = j["anchor"].value("alt", 0.0);
            b.anchor = GeoAnchor::fromWGS84(g);
        }

        site_ptr->buildings[b.id] = std::move(b);
        return crow::response(201, "created");
    });

    // GET /building/<id> — full building layout
    CROW_ROUTE(app, "/building/<str>")
    ([](const std::string& bid){
        std::lock_guard<std::mutex> lock(world.mtx);
        auto* b = world.findBuilding(bid);
        if (!b) return crow::response(404, "building not found");
        return crow::response{buildingToJson(*b).dump()};
    });

    // POST /building/<id>/floor — add a floor
    CROW_ROUTE(app, "/building/<str>/floor").methods("POST"_method)
    ([](const crow::request& req, const std::string& bid){
        std::lock_guard<std::mutex> lock(world.mtx);
        auto* b = world.findBuilding(bid);
        if (!b) return crow::response(404, "building not found");

        auto j = json::parse(req.body);
        Floor f;
        f.id = j["id"];
        f.label = j.value("label", f.id);
        f.elevation = j.value("elevation", 0.0f);
        f.height = j.value("height", 3.0f);

        if (j.contains("walls"))
            for (auto& wj : j["walls"])
                f.walls.push_back(wallFromJson(wj));

        if (j.contains("openings"))
            for (auto& oj : j["openings"])
                f.openings.push_back(openingFromJson(oj));

        b->floors[f.id] = std::move(f);
        return crow::response(201, "created");
    });

    // GET /building/<id>/floor/<fid> — get floor layout
    CROW_ROUTE(app, "/building/<str>/floor/<str>")
    ([](const std::string& bid, const std::string& fid){
        std::lock_guard<std::mutex> lock(world.mtx);
        auto* b = world.findBuilding(bid);
        if (!b) return crow::response(404, "building not found");
        if (!b->floors.count(fid)) return crow::response(404, "floor not found");
        return crow::response{floorToJson(b->floors[fid]).dump()};
    });

    // POST /building/<id>/floor/<fid>/zone — add zone to floor
    CROW_ROUTE(app, "/building/<str>/floor/<str>/zone").methods("POST"_method)
    ([](const crow::request& req, const std::string& bid, const std::string& fid){
        std::lock_guard<std::mutex> lock(world.mtx);
        auto* b = world.findBuilding(bid);
        if (!b) return crow::response(404, "building not found");
        if (!b->floors.count(fid)) return crow::response(404, "floor not found");

        auto j = json::parse(req.body);
        Zone z;
        z.id = j["id"];
        z.label = j.value("label", z.id);
        z.floor_z = j.value("floor_z", 0.0f);
        z.ceiling_height = j.value("ceiling_height", 3.0f);

        if (j.contains("boundary"))
            for (auto& pt : j["boundary"])
                z.boundary.push_back(vec2FromJson(pt));

        b->floors[fid].zones[z.id] = std::move(z);
        return crow::response(201, "created");
    });

    // POST /building/<id>/floor/<fid>/infrastructure — add ducts, elevators, stairwells
    CROW_ROUTE(app, "/building/<str>/floor/<str>/infrastructure").methods("POST"_method)
    ([](const crow::request& req, const std::string& bid, const std::string& fid){
        std::lock_guard<std::mutex> lock(world.mtx);
        auto* b = world.findBuilding(bid);
        if (!b) return crow::response(404, "building not found");
        if (!b->floors.count(fid)) return crow::response(404, "floor not found");

        auto j = json::parse(req.body);

        // Duct networks
        if (j.contains("duct_networks")) {
            for (auto& dnj : j["duct_networks"]) {
                DuctNetwork dn;
                dn.id = dnj["id"];
                dn.label = dnj.value("label", "");
                if (dnj.contains("segments"))
                    for (auto& sj : dnj["segments"])
                        dn.segments.push_back(ductSegmentFromJson(sj));
                if (dnj.contains("terminals"))
                    dn.terminal_opening_ids = dnj["terminals"].get<std::vector<std::string>>();
                b->floors[fid].duct_networks.push_back(std::move(dn));
            }
        }

        // Elevators (building-level, but submitted per floor reference)
        if (j.contains("elevators")) {
            for (auto& ej : j["elevators"]) {
                ElevatorShaft es;
                es.id = ej["id"];
                es.position = vec3FromJson(ej["position"]);
                es.dimensions = vec3FromJson(ej["dimensions"]);
                if (ej.contains("floors"))
                    es.floor_ids = ej["floors"].get<std::vector<std::string>>();
                b->elevators.push_back(std::move(es));
            }
        }

        // Stairwells
        if (j.contains("stairwells")) {
            for (auto& sj : j["stairwells"]) {
                StairwellSegment ss;
                ss.id = sj["id"];
                ss.from_floor_id = sj["from_floor"];
                ss.to_floor_id = sj["to_floor"];
                ss.position = vec3FromJson(sj["position"]);
                ss.dimensions = vec3FromJson(sj["dimensions"]);
                b->stairwells.push_back(std::move(ss));
            }
        }

        // Additional openings (vents, access panels)
        if (j.contains("openings")) {
            for (auto& oj : j["openings"])
                b->floors[fid].openings.push_back(openingFromJson(oj));
        }

        return crow::response(201, "created");
    });

    // POST /building/<id>/floor/<fid>/cloud — upload PCD data for a floor
    CROW_ROUTE(app, "/building/<str>/floor/<str>/cloud").methods("POST"_method)
    ([](const crow::request& req, const std::string& bid, const std::string& fid){
        std::lock_guard<std::mutex> lock(world.mtx);
        auto* b = world.findBuilding(bid);
        if (!b) return crow::response(404, "building not found");
        if (!b->floors.count(fid)) return crow::response(404, "floor not found");

        auto& floor = b->floors[fid];

        // Accept binary float32 [x,y,z,...] in request body
        const float* raw = reinterpret_cast<const float*>(req.body.data());
        size_t num_floats = req.body.size() / sizeof(float);
        size_t num_points = num_floats / 3;

        floor.cloud->clear();
        floor.cloud->reserve(num_points);
        for (size_t i = 0; i < num_points; ++i) {
            pcl::PointXYZ pt;
            pt.x = raw[i * 3 + 0];
            pt.y = raw[i * 3 + 1];
            pt.z = raw[i * 3 + 2];
            floor.cloud->push_back(pt);
        }

        floor.buildOctree();
        return crow::response(200, "cloud loaded, " + std::to_string(num_points) + " points");
    });

    // GET /building/<id>/floor/<fid>/cloud — get floor point cloud as binary
    CROW_ROUTE(app, "/building/<str>/floor/<str>/cloud")
    ([](const std::string& bid, const std::string& fid){
        std::lock_guard<std::mutex> lock(world.mtx);
        auto* b = world.findBuilding(bid);
        if (!b) return crow::response(404, "building not found");
        if (!b->floors.count(fid)) return crow::response(404, "floor not found");

        auto& floor = b->floors[fid];
        if (!floor.has_cloud)
            return crow::response(204, "no cloud data");

        std::vector<float> data;
        data.reserve(floor.cloud->size() * 3);
        for (auto& p : floor.cloud->points) {
            data.push_back(p.x);
            data.push_back(p.y);
            data.push_back(p.z);
        }

        return crow::response(
            std::string(reinterpret_cast<char*>(data.data()),
                        data.size() * sizeof(float)));
    });

    // ── Sensor management ───────────────────────────────────────────────

    // POST /building/<id>/sensor — register sensor
    CROW_ROUTE(app, "/building/<str>/sensor").methods("POST"_method)
    ([](const crow::request& req, const std::string& bid){
        std::lock_guard<std::mutex> lock(world.mtx);
        auto* b = world.findBuilding(bid);
        if (!b) return crow::response(404, "building not found");

        auto j = json::parse(req.body);
        Sensor s;
        s.id = j["id"];
        s.type = static_cast<SensorType>(j["type"].get<int>());
        s.building_id = bid;
        s.floor_id = j.value("floor_id", "");
        s.zone_id = j.value("zone_id", "");
        s.view_degrees = j.value("view_degrees", 0.0f);
        s.view_range = j.value("view_range", 0.0f);
        s.euid = j.value("euid", "");
        s.ip = j.value("ip", "");
        s.pskd = j.value("pskd", "");

        if (j.contains("position"))
            s.pose.position = vec3FromJson(j["position"]);

        // Register in zone's sensor list if zone specified
        if (!s.floor_id.empty() && !s.zone_id.empty()) {
            if (b->floors.count(s.floor_id) &&
                b->floors[s.floor_id].zones.count(s.zone_id))
                b->floors[s.floor_id].zones[s.zone_id].sensor_ids.push_back(s.id);
        }

        b->sensors[s.id] = std::move(s);
        return crow::response(201, "created");
    });

    // GET /building/<id>/sensors — list all sensors in building
    CROW_ROUTE(app, "/building/<str>/sensors")
    ([](const std::string& bid){
        std::lock_guard<std::mutex> lock(world.mtx);
        auto* b = world.findBuilding(bid);
        if (!b) return crow::response(404, "building not found");

        json j = json::array();
        for (auto& [sid, s] : b->sensors)
            j.push_back(sensorToJson(s));
        return crow::response{j.dump()};
    });

    // POST /sensor/<id>/reading — submit sensor reading
    CROW_ROUTE(app, "/sensor/<str>/reading").methods("POST"_method)
    ([](const crow::request& req, const std::string& sid){
        std::lock_guard<std::mutex> lock(world.mtx);
        auto j = json::parse(req.body);

        SensorReading r;
        r.sensor_id = sid;
        r.timestamp = j.value("timestamp",
            static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count()));
        r.value = j["value"];
        r.unit = j.value("unit", "");
        if (j.contains("position"))
            r.position = vec3FromJson(j["position"]);

        world.readings.push_back(std::move(r));
        return crow::response(201, "recorded");
    });

    // ── City / hierarchy queries ────────────────────────────────────────

    // GET /city/<id>/buildings — list buildings in a city
    CROW_ROUTE(app, "/city/<str>/buildings")
    ([](const std::string& ctid){
        std::lock_guard<std::mutex> lock(world.mtx);
        json result = json::array();

        for (auto& [cid, country] : world.countries)
            for (auto& [sid, state] : country.states)
                if (state.cities.count(ctid))
                    for (auto& [stid, site] : state.cities[ctid].sites)
                        for (auto& [bid, building] : site.buildings)
                            result.push_back({
                                {"id", building.id},
                                {"name", building.name},
                                {"site", site.name},
                                {"anchor", {{"lat", building.anchor.wgs84.lat_deg},
                                            {"lon", building.anchor.wgs84.lon_deg},
                                            {"alt", building.anchor.wgs84.alt_m}}}
                            });

        return crow::response{result.dump()};
    });

    // GET /world/tree — full hierarchy summary
    CROW_ROUTE(app, "/world/tree")
    ([](){
        std::lock_guard<std::mutex> lock(world.mtx);
        json tree = json::object();

        for (auto& [cid, country] : world.countries) {
            json states_j = json::object();
            for (auto& [sid, state] : country.states) {
                json cities_j = json::object();
                for (auto& [ctid, city] : state.cities) {
                    json sites_j = json::object();
                    for (auto& [stid, site] : city.sites) {
                        json buildings_j = json::array();
                        for (auto& [bid, building] : site.buildings) {
                            json floors_j = json::array();
                            for (auto& [fid, floor] : building.floors) {
                                json zones_j = json::array();
                                for (auto& [zid, zone] : floor.zones)
                                    zones_j.push_back({{"id", zid}, {"label", zone.label}});
                                floors_j.push_back({{"id", fid}, {"label", floor.label},
                                                    {"zones", zones_j}, {"has_cloud", floor.has_cloud}});
                            }
                            buildings_j.push_back({{"id", bid}, {"name", building.name},
                                                   {"floors", floors_j},
                                                   {"sensor_count", building.sensors.size()}});
                        }
                        sites_j[stid] = {{"name", site.name}, {"buildings", buildings_j}};
                    }
                    cities_j[ctid] = {{"name", city.name}, {"sites", sites_j}};
                }
                states_j[sid] = {{"name", state.name}, {"cities", cities_j}};
            }
            tree[cid] = {{"name", country.name}, {"iso", country.iso_code}, {"states", states_j}};
        }

        json result = {
            {"hierarchy", tree},
            {"global_cloud_loaded", world.has_global_cloud},
            {"slam_nodes", world.slam_nodes.size()},
            {"total_readings", world.readings.size()}
        };

        return crow::response{result.dump()};
    });

    // ── IAM management ──────────────────────────────────────────────────

    // POST /iam/identity — register identity
    CROW_ROUTE(app, "/iam/identity").methods("POST"_method)
    ([](const crow::request& req){
        auto j = json::parse(req.body);

        Identity ident;
        ident.id = j["id"];
        ident.name = j["name"];

        if (j.contains("permissions")) {
            for (auto& pj : j["permissions"]) {
                Permission perm;
                perm.role = static_cast<Role>(pj["role"].get<int>());
                perm.scope.level = static_cast<ScopeLevel>(pj["scope_level"].get<int>());
                perm.scope.entity_id = pj.value("scope_entity", "*");
                ident.permissions.push_back(perm);
            }
        }

        identity_store[ident.id] = std::move(ident);
        return crow::response(201, "identity registered");
    });

    // GET /iam/check — check access: ?identity=X&role=N&building=Y (or &city=Z etc.)
    CROW_ROUTE(app, "/iam/check")
    ([](const crow::request& req){
        std::lock_guard<std::mutex> lock(world.mtx);
        auto identity_id = req.url_params.get("identity");
        auto role_str = req.url_params.get("role");

        if (!identity_id || !role_str)
            return crow::response(400, "missing identity or role param");

        auto it = identity_store.find(identity_id);
        if (it == identity_store.end())
            return crow::response(404, "identity not found");

        Role required = static_cast<Role>(std::stoi(role_str));

        // Build ancestry from query params
        std::vector<std::pair<ScopeLevel, std::string>> ancestry;

        auto bid = req.url_params.get("building");
        auto fid = req.url_params.get("floor");
        auto zid = req.url_params.get("zone");
        auto ctid = req.url_params.get("city");

        if (bid) {
            if (zid && fid)
                ancestry = world.zoneAncestry(bid, fid, zid);
            else if (fid)
                ancestry = world.floorAncestry(bid, fid);
            else
                ancestry = world.buildingAncestry(bid);
        } else if (ctid) {
            ancestry = world.cityAncestry(ctid);
        }

        bool allowed = it->second.hasAccess(required, ancestry);
        json result = {{"allowed", allowed}, {"identity", identity_id}};
        return crow::response{result.dump()};
    });

    // ── Coordinate conversion utility ───────────────────────────────────

    // POST /geo/convert — convert between coordinate systems
    CROW_ROUTE(app, "/geo/convert").methods("POST"_method)
    ([](const crow::request& req){
        auto j = json::parse(req.body);
        std::string from = j["from"];   // "wgs84", "ecef", "building_local"
        std::string to = j["to"];

        json result;

        if (from == "wgs84" && to == "ecef") {
            WGS84 g{j["lat"], j["lon"], j.value("alt", 0.0)};
            ECEF e = wgs84ToECEF(g);
            result = {{"x", e.x}, {"y", e.y}, {"z", e.z}};
        }
        else if (from == "ecef" && to == "wgs84") {
            ECEF e{j["x"], j["y"], j["z"]};
            WGS84 g = ecefToWGS84(e);
            result = {{"lat", g.lat_deg}, {"lon", g.lon_deg}, {"alt", g.alt_m}};
        }
        else if (from == "wgs84" && to == "building_local") {
            std::string bid = j["building_id"];
            std::lock_guard<std::mutex> lock(world.mtx);
            auto* b = world.findBuilding(bid);
            if (!b) return crow::response(404, "building not found");

            WGS84 g{j["lat"], j["lon"], j.value("alt", 0.0)};
            ECEF e = wgs84ToECEF(g);
            Vec3 local = b->toLocal(e);
            result = {{"x", local.x()}, {"y", local.y()}, {"z", local.z()}};
        }
        else if (from == "building_local" && to == "wgs84") {
            std::string bid = j["building_id"];
            std::lock_guard<std::mutex> lock(world.mtx);
            auto* b = world.findBuilding(bid);
            if (!b) return crow::response(404, "building not found");

            Vec3 local(j["x"], j["y"], j["z"]);
            ECEF e = b->toGlobal(local);
            WGS84 g = ecefToWGS84(e);
            result = {{"lat", g.lat_deg}, {"lon", g.lon_deg}, {"alt", g.alt_m}};
        }
        else {
            return crow::response(400, "unsupported conversion: " + from + " -> " + to);
        }

        return crow::response{result.dump()};
    });

    // ── Chunk REST endpoints ───────────────────────────────────────────

    // GET /chunk/<id> — fetch a single chunk's points as binary
    // Query params: ?detail=N (sub-levels to descend, default 2)
    //               ?quantize=1 (return uint16 quantized)
    CROW_ROUTE(app, "/chunk/<uint>")
    ([](const crow::request& req, uint64_t chunk_id){
        std::lock_guard<std::mutex> lock(world.mtx);

        auto it = octree_registry.find(chunk_id);
        if (it == octree_registry.end())
            return crow::response(404, "chunk not found");

        const OctreeNode* node = it->second;
        int detail = 2;
        bool do_quantize = false;

        auto detail_param = req.url_params.get("detail");
        if (detail_param) detail = std::stoi(detail_param);
        auto q_param = req.url_params.get("quantize");
        if (q_param && std::string(q_param) == "1") do_quantize = true;

        std::vector<Vec3> pts = getChunkPoints(chunk_id, detail);
        if (pts.empty())
            return crow::response(204, "empty chunk");

        if (do_quantize) {
            QuantizedChunk qc = quantizeChunk(chunk_id, pts);
            return crow::response(packChunkQuantized(qc, node->depth));
        }

        return crow::response(packChunk(chunk_id, node->depth, pts));
    });

    // GET /chunk/<id>/info — get chunk metadata as JSON
    CROW_ROUTE(app, "/chunk/<uint>/info")
    ([](uint64_t chunk_id){
        std::lock_guard<std::mutex> lock(world.mtx);

        auto it = octree_registry.find(chunk_id);
        if (it == octree_registry.end())
            return crow::response(404, "chunk not found");

        const OctreeNode* node = it->second;
        json result = {
            {"id", node->node_id},
            {"depth", node->depth},
            {"is_leaf", node->is_leaf},
            {"point_count", node->point_count},
            {"centroid", {node->centroid.x(), node->centroid.y(), node->centroid.z()}},
            {"bounds", {
                {"min", {node->bounds.min.x(), node->bounds.min.y(), node->bounds.min.z()}},
                {"max", {node->bounds.max.x(), node->bounds.max.y(), node->bounds.max.z()}}
            }},
            {"children", json::array()}
        };

        if (!node->is_leaf) {
            for (int i = 0; i < 8; ++i) {
                if (node->children[i])
                    result["children"].push_back(node->children[i]->node_id);
            }
        }

        return crow::response{result.dump()};
    });

    // POST /chunks/query — query visible chunks for a given pose (stateless, no WebSocket needed)
    // Body: {"x":..,"y":..,"z":..,"qw":..,"qx":..,"qy":..,"qz":..,
    //        "building_id":"..","floor_id":"..","lod_bands":[...]}
    CROW_ROUTE(app, "/chunks/query").methods("POST"_method)
    ([](const crow::request& req){
        std::lock_guard<std::mutex> lock(world.mtx);
        auto j = json::parse(req.body);

        Vec3 pos(j["x"].get<float>(), j["y"].get<float>(), j["z"].get<float>());
        Quat ori(j["qw"].get<float>(), j["qx"].get<float>(),
                 j["qy"].get<float>(), j["qz"].get<float>());

        // Resolve octree target
        OctreeNode* octree = &world.global_octree;
        if (j.contains("building_id")) {
            auto* b = world.findBuilding(j["building_id"].get<std::string>());
            if (b && j.contains("floor_id")) {
                std::string fid = j["floor_id"];
                if (b->floors.count(fid))
                    octree = &b->floors[fid].octree;
            }
        }

        // LOD bands
        std::vector<LODBand> bands = DEFAULT_LOD_BANDS;
        if (j.contains("lod_bands")) {
            bands.clear();
            for (auto& band : j["lod_bands"])
                bands.push_back({band["distance"].get<float>(), band["depth"].get<int>()});
        }

        Pose cam_pose;
        cam_pose.position = pos;
        cam_pose.orientation = ori;
        Mat4 vp = world.projection * cam_pose.viewMatrix();
        Frustum f = extractFrustum(vp);

        std::vector<ChunkDescriptor> manifest;
        queryChunkedLOD(*octree, f, pos, bands, manifest);

        // Sort by distance (closest first)
        std::sort(manifest.begin(), manifest.end(),
            [&pos](const ChunkDescriptor& a, const ChunkDescriptor& b) {
                return (pos - a.bounds.center()).squaredNorm() <
                       (pos - b.bounds.center()).squaredNorm();
            });

        json result = {{"type", "manifest"}};
        json chunks_j = json::array();
        for (auto& desc : manifest)
            chunks_j.push_back(desc.toJson());
        result["chunks"] = chunks_j;
        result["total_chunks"] = manifest.size();

        return crow::response{result.dump()};
    });

    // GET /octree/stats — octree statistics
    CROW_ROUTE(app, "/octree/stats")
    ([](){
        std::lock_guard<std::mutex> lock(world.mtx);

        // Count nodes by depth
        std::unordered_map<int, uint32_t> depth_counts;
        uint64_t total_points = 0;
        uint32_t leaf_count = 0;

        for (auto& [id, node] : octree_registry) {
            depth_counts[node->depth]++;
            if (node->is_leaf) {
                leaf_count++;
                total_points += node->points.size();
            }
        }

        json depths = json::object();
        for (auto& [d, c] : depth_counts)
            depths[std::to_string(d)] = c;

        json result = {
            {"total_nodes", octree_registry.size()},
            {"leaf_nodes", leaf_count},
            {"total_points", total_points},
            {"nodes_by_depth", depths},
            {"lod_bands", json::array()}
        };

        for (auto& band : DEFAULT_LOD_BANDS)
            result["lod_bands"].push_back({
                {"max_distance", band.max_distance},
                {"max_depth", band.max_depth}
            });

        return crow::response{result.dump()};
    });

    // ════════════════════════════════════════════════════════════════════
    // OSM — BASE LAYER ROUTES
    // ════════════════════════════════════════════════════════════════════

    // POST /osm/fetch — fetch OSM data for a bounding box via Overpass API
    // Body: {"south":..,"west":..,"north":..,"east":..}
    // or:   {"lat":..,"lon":..,"radius_km":..}  (generates bbox from center)
    CROW_ROUTE(app, "/osm/fetch").methods("POST"_method)
    ([](const crow::request& req){
        auto j = json::parse(req.body);

        OSMBBox bbox;
        if (j.contains("south")) {
            bbox.south = j["south"];
            bbox.west  = j["west"];
            bbox.north = j["north"];
            bbox.east  = j["east"];
        } else if (j.contains("lat") && j.contains("lon")) {
            double lat = j["lat"];
            double lon = j["lon"];
            double r_km = j.value("radius_km", 1.0);
            double dlat = r_km / 111.0;
            double dlon = r_km / (111.0 * std::cos(lat * M_PI / 180.0));
            bbox = {lat - dlat, lon - dlon, lat + dlat, lon + dlon};
        } else {
            return crow::response(400, "provide south/west/north/east or lat/lon/radius_km");
        }

        // Build Overpass query
        std::string query = buildOverpassQuery(bbox);

        // Create tile
        OSMTile tile;
        std::ostringstream tid;
        tid << "tile_" << std::fixed << bbox.center().lat_deg << "_" << bbox.center().lon_deg;
        tile.id = tid.str();
        tile.bbox = bbox;
        tile.anchor = GeoAnchor::fromWGS84(bbox.center());
        tile.fetched_at = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count());

        // If the request body includes inline OSM JSON data (for offline/testing),
        // parse it directly instead of calling Overpass
        if (j.contains("data")) {
            parseOverpassResponse(j["data"], tile);
        } else {
            // Return the query for the client to execute against Overpass API
            // (server doesn't make outbound HTTP calls to Overpass directly —
            //  the client or a proxy fetches and POSTs the result back via /osm/load)
            json result = {
                {"tile_id", tile.id},
                {"overpass_query", query},
                {"bbox", {{"south", bbox.south}, {"west", bbox.west},
                          {"north", bbox.north}, {"east", bbox.east}}},
                {"hint", "POST the Overpass JSON response to /osm/load with tile_id"}
            };
            // Still register the empty tile so /osm/load can populate it
            std::lock_guard<std::mutex> lock(osm_state.mtx);
            tile.loaded = false;
            osm_state.tiles[tile.id] = std::move(tile);
            return crow::response{result.dump()};
        }

        tile.projectToENU();
        tile.loaded = true;

        json result = {
            {"tile_id", tile.id},
            {"nodes", tile.nodes.size()},
            {"ways", tile.ways.size()},
            {"relations", tile.relations.size()}
        };

        // Count feature types
        int buildings = 0, roads = 0, water = 0, other = 0;
        for (auto& [wid, w] : tile.ways) {
            if (w.feature == OSMFeatureType::BUILDING) buildings++;
            else if (w.feature == OSMFeatureType::ROAD || w.feature == OSMFeatureType::FOOTPATH) roads++;
            else if (w.feature == OSMFeatureType::WATERWAY) water++;
            else other++;
        }
        result["summary"] = {{"buildings", buildings}, {"roads", roads},
                              {"waterways", water}, {"other", other}};

        std::lock_guard<std::mutex> lock(osm_state.mtx);
        osm_state.tiles[tile.id] = std::move(tile);
        return crow::response{result.dump()};
    });

    // POST /osm/load — load pre-fetched Overpass JSON response into a tile
    // Body: {"tile_id":"...", "data": <overpass JSON response>}
    CROW_ROUTE(app, "/osm/load").methods("POST"_method)
    ([](const crow::request& req){
        auto j = json::parse(req.body);
        std::string tile_id = j["tile_id"];

        std::lock_guard<std::mutex> lock(osm_state.mtx);
        auto it = osm_state.tiles.find(tile_id);
        if (it == osm_state.tiles.end())
            return crow::response(404, "tile not found — call /osm/fetch first");

        auto& tile = it->second;
        parseOverpassResponse(j["data"], tile);
        tile.projectToENU();
        tile.loaded = true;
        tile.fetched_at = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count());

        int buildings = 0, roads = 0;
        for (auto& [wid, w] : tile.ways) {
            if (w.feature == OSMFeatureType::BUILDING) buildings++;
            else if (w.feature == OSMFeatureType::ROAD || w.feature == OSMFeatureType::FOOTPATH) roads++;
        }

        json result = {{"tile_id", tile_id}, {"loaded", true},
                        {"nodes", tile.nodes.size()}, {"ways", tile.ways.size()},
                        {"buildings", buildings}, {"roads", roads}};
        return crow::response{result.dump()};
    });

    // GET /osm/tiles — list loaded tiles
    CROW_ROUTE(app, "/osm/tiles")
    ([](){
        std::lock_guard<std::mutex> lock(osm_state.mtx);
        json result = json::array();
        for (auto& [tid, tile] : osm_state.tiles) {
            int buildings = 0, roads = 0;
            for (auto& [wid, w] : tile.ways) {
                if (w.feature == OSMFeatureType::BUILDING) buildings++;
                else if (w.feature == OSMFeatureType::ROAD || w.feature == OSMFeatureType::FOOTPATH) roads++;
            }
            result.push_back({
                {"id", tile.id}, {"loaded", tile.loaded},
                {"bbox", {{"south", tile.bbox.south}, {"west", tile.bbox.west},
                          {"north", tile.bbox.north}, {"east", tile.bbox.east}}},
                {"anchor", {{"lat", tile.anchor.wgs84.lat_deg},
                            {"lon", tile.anchor.wgs84.lon_deg}}},
                {"nodes", tile.nodes.size()}, {"ways", tile.ways.size()},
                {"buildings", buildings}, {"roads", roads},
                {"fetched_at", tile.fetched_at}
            });
        }
        return crow::response{result.dump()};
    });

    // GET /osm/tile/<id> — get all ways in a tile (buildings, roads, etc.)
    // Query: ?feature=building|road|water|all (default: all)
    //        ?format=geojson|flat (default: flat)
    CROW_ROUTE(app, "/osm/tile/<str>")
    ([](const crow::request& req, const std::string& tile_id){
        std::lock_guard<std::mutex> lock(osm_state.mtx);
        auto it = osm_state.tiles.find(tile_id);
        if (it == osm_state.tiles.end())
            return crow::response(404, "tile not found");
        if (!it->second.loaded)
            return crow::response(204, "tile registered but not loaded yet");

        auto& tile = it->second;
        std::string feature_filter = "all";
        auto ff = req.url_params.get("feature");
        if (ff) feature_filter = ff;

        json ways_j = json::array();
        for (auto& [wid, w] : tile.ways) {
            if (feature_filter != "all") {
                if (feature_filter == "building" && w.feature != OSMFeatureType::BUILDING) continue;
                if (feature_filter == "road" && w.feature != OSMFeatureType::ROAD && w.feature != OSMFeatureType::FOOTPATH) continue;
                if (feature_filter == "water" && w.feature != OSMFeatureType::WATERWAY) continue;
            }
            ways_j.push_back(osmWayToJson(w, tile));
        }

        // Include POI nodes (amenities, shops)
        json pois_j = json::array();
        for (auto& [nid, n] : tile.nodes) {
            if (n.tags.empty()) continue;
            if (n.tags.count("amenity") || n.tags.count("shop"))
                pois_j.push_back(osmNodeToJson(n));
        }

        json result = {
            {"tile_id", tile_id},
            {"anchor", {{"lat", tile.anchor.wgs84.lat_deg},
                        {"lon", tile.anchor.wgs84.lon_deg}}},
            {"ways", ways_j},
            {"pois", pois_j}
        };
        return crow::response{result.dump()};
    });

    // GET /osm/tile/<id>/buildings — get extruded building geometry
    // Returns triangle vertices for 3D rendering of all building outlines
    CROW_ROUTE(app, "/osm/tile/<str>/buildings")
    ([](const crow::request& req, const std::string& tile_id){
        std::lock_guard<std::mutex> lock(osm_state.mtx);
        auto it = osm_state.tiles.find(tile_id);
        if (it == osm_state.tiles.end())
            return crow::response(404, "tile not found");

        auto& tile = it->second;
        auto fmt = req.url_params.get("format");
        bool binary = (fmt && std::string(fmt) == "binary");

        if (binary) {
            // Pack all building triangles as binary float32
            std::vector<float> all_verts;
            for (auto& [wid, w] : tile.ways) {
                if (w.feature != OSMFeatureType::BUILDING) continue;
                auto verts = tile.extrudeBuilding(w);
                all_verts.insert(all_verts.end(), verts.begin(), verts.end());
            }
            uint32_t tri_count = static_cast<uint32_t>(all_verts.size() / 9);
            std::string buf(4 + all_verts.size() * 4, '\0');
            std::memcpy(buf.data(), &tri_count, 4);
            std::memcpy(buf.data() + 4, all_verts.data(), all_verts.size() * 4);
            return crow::response(buf);
        }

        // JSON format: per-building info with availability
        json buildings_j = json::array();
        for (auto& [wid, w] : tile.ways) {
            if (w.feature != OSMFeatureType::BUILDING) continue;

            json bj = osmWayToJson(w, tile);
            bj["triangle_count"] = static_cast<int>(tile.extrudeBuilding(w).size() / 9);

            // Check if this OSM building is linked to a detailed Building model
            if (!w.linked_building_id.empty()) {
                std::lock_guard<std::mutex> wlock(world.mtx);
                auto* b = world.findBuilding(w.linked_building_id);
                if (b) {
                    bool osm_linked = true;
                    bj["detail"] = computeAvailability(*b, osm_linked).toJson();
                }
            }

            buildings_j.push_back(bj);
        }

        json result = {{"tile_id", tile_id}, {"buildings", buildings_j}};
        return crow::response{result.dump()};
    });

    // POST /osm/link — link an OSM building way to a Building model
    // Body: {"osm_way_id": 123456, "building_id": "bld-001"}
    CROW_ROUTE(app, "/osm/link").methods("POST"_method)
    ([](const crow::request& req){
        auto j = json::parse(req.body);
        int64_t osm_way_id = j["osm_way_id"].get<int64_t>();
        std::string building_id = j["building_id"];

        // Verify the building exists
        {
            std::lock_guard<std::mutex> lock(world.mtx);
            if (!world.findBuilding(building_id))
                return crow::response(404, "building not found");
        }

        std::lock_guard<std::mutex> lock(osm_state.mtx);

        // Verify the OSM way exists in some tile
        bool found = false;
        for (auto& [tid, tile] : osm_state.tiles) {
            if (tile.ways.count(osm_way_id)) {
                found = true;
                break;
            }
        }
        if (!found)
            return crow::response(404, "OSM way not found in any loaded tile");

        osm_state.linkBuilding(osm_way_id, building_id);

        json result = {{"linked", true}, {"osm_way_id", osm_way_id},
                        {"building_id", building_id}};
        return crow::response{result.dump()};
    });

    // GET /osm/links — list all OSM↔Building linkages
    CROW_ROUTE(app, "/osm/links")
    ([](){
        std::lock_guard<std::mutex> lock(osm_state.mtx);
        json result = json::array();
        for (auto& [way_id, bid] : osm_state.osm_to_building)
            result.push_back({{"osm_way_id", way_id}, {"building_id", bid}});
        return crow::response{result.dump()};
    });

    // GET /osm/tile/<id>/roads — get road polylines as ENU coordinates
    CROW_ROUTE(app, "/osm/tile/<str>/roads")
    ([](const std::string& tile_id){
        std::lock_guard<std::mutex> lock(osm_state.mtx);
        auto it = osm_state.tiles.find(tile_id);
        if (it == osm_state.tiles.end())
            return crow::response(404, "tile not found");

        auto& tile = it->second;
        json roads_j = json::array();
        for (auto& [wid, w] : tile.ways) {
            if (w.feature != OSMFeatureType::ROAD && w.feature != OSMFeatureType::FOOTPATH)
                continue;

            json road = {{"id", w.id}, {"feature", static_cast<int>(w.feature)}};
            if (w.tags.count("name")) road["name"] = w.tags.at("name");
            if (w.tags.count("highway")) road["highway"] = w.tags.at("highway");
            if (w.tags.count("lanes")) road["lanes"] = w.tags.at("lanes");

            // Road width heuristic from highway type
            float width = 6.0f;  // default 2-lane road
            if (w.tags.count("highway")) {
                auto& hw = w.tags.at("highway");
                if (hw == "motorway" || hw == "trunk") width = 14.0f;
                else if (hw == "primary") width = 10.0f;
                else if (hw == "secondary") width = 8.0f;
                else if (hw == "tertiary" || hw == "residential") width = 6.0f;
                else if (hw == "footway" || hw == "path" || hw == "cycleway") width = 2.0f;
                else if (hw == "service") width = 4.0f;
            }
            road["width"] = width;

            // Polyline coords
            json coords = json::array();
            for (auto nid : w.node_refs) {
                auto nit = tile.nodes.find(nid);
                if (nit != tile.nodes.end())
                    coords.push_back({nit->second.enu.x(), nit->second.enu.y(), 0.0f});
            }
            road["coords"] = coords;
            roads_j.push_back(road);
        }

        return crow::response{json({{"tile_id", tile_id}, {"roads", roads_j}}).dump()};
    });

    // ════════════════════════════════════════════════════════════════════
    // PROGRESSIVE DETAIL — per-building availability
    // ════════════════════════════════════════════════════════════════════

    // GET /building/<id>/detail — what data layers are available for this building
    CROW_ROUTE(app, "/building/<str>/detail")
    ([](const std::string& bid){
        std::lock_guard<std::mutex> lock(world.mtx);
        auto* b = world.findBuilding(bid);
        if (!b) return crow::response(404, "building not found");

        bool osm_linked = false;
        {
            std::lock_guard<std::mutex> olock(osm_state.mtx);
            osm_linked = osm_state.building_to_osm.count(bid) > 0;
        }

        auto da = computeAvailability(*b, osm_linked);

        // Check for movement data
        {
            std::lock_guard<std::mutex> olock(osm_state.mtx);
            for (auto& [key, hm] : osm_state.heatmaps) {
                if (hm.building_id == bid) {
                    da.has_movement = true;
                    da.max_detail = DetailLevel::L6_MOVEMENT;
                    break;
                }
            }
        }

        json result = da.toJson();
        result["building_id"] = bid;
        result["building_name"] = b->name;

        // Include OSM link info if present
        {
            std::lock_guard<std::mutex> olock(osm_state.mtx);
            if (osm_state.building_to_osm.count(bid))
                result["osm_way_id"] = osm_state.building_to_osm[bid];
        }

        return crow::response{result.dump()};
    });

    // GET /building/<id>/progressive — fetch all available data for a building
    // in a single response, layered by detail level.
    // Only includes data that actually exists — sparse is fine.
    // Query: ?max_level=N (0-6, default: all available)
    CROW_ROUTE(app, "/building/<str>/progressive")
    ([](const crow::request& req, const std::string& bid){
        std::lock_guard<std::mutex> lock(world.mtx);
        auto* b = world.findBuilding(bid);
        if (!b) return crow::response(404, "building not found");

        int max_level = 6;
        auto ml = req.url_params.get("max_level");
        if (ml) max_level = std::stoi(ml);

        json result = {{"building_id", bid}, {"name", b->name}, {"layers", json::object()}};

        // L1: Building outline (from OSM if linked)
        if (max_level >= 1) {
            std::lock_guard<std::mutex> olock(osm_state.mtx);
            if (osm_state.building_to_osm.count(bid)) {
                int64_t way_id = osm_state.building_to_osm[bid];
                for (auto& [tid, tile] : osm_state.tiles) {
                    if (tile.ways.count(way_id)) {
                        auto& w = tile.ways[way_id];
                        result["layers"]["outline"] = osmWayToJson(w, tile);
                        break;
                    }
                }
            }
            result["layers"]["anchor"] = {
                {"lat", b->anchor.wgs84.lat_deg},
                {"lon", b->anchor.wgs84.lon_deg},
                {"alt", b->anchor.wgs84.alt_m}
            };
        }

        // L2: Floor plans
        if (max_level >= 2 && !b->floors.empty()) {
            json floors_j = json::object();
            for (auto& [fid, f] : b->floors) {
                json fj = {{"id", f.id}, {"label", f.label},
                           {"elevation", f.elevation}, {"height", f.height},
                           {"has_cloud", f.has_cloud},
                           {"wall_count", f.walls.size()},
                           {"zone_count", f.zones.size()}};

                // L3: Zones/stores
                if (max_level >= 3 && !f.zones.empty()) {
                    json zones_j = json::object();
                    for (auto& [zid, z] : f.zones)
                        zones_j[zid] = zoneToJson(z);
                    fj["zones"] = zones_j;
                }

                // Include walls for floor layout rendering
                if (max_level >= 2) {
                    json walls_j = json::array();
                    for (auto& w : f.walls) walls_j.push_back(wallToJson(w));
                    fj["walls"] = walls_j;

                    json openings_j = json::array();
                    for (auto& o : f.openings) openings_j.push_back(openingToJson(o));
                    fj["openings"] = openings_j;
                }

                // L4: Infrastructure
                if (max_level >= 4 && !f.duct_networks.empty()) {
                    json ducts_j = json::array();
                    for (auto& d : f.duct_networks) ducts_j.push_back(ductNetworkToJson(d));
                    fj["duct_networks"] = ducts_j;
                }

                floors_j[fid] = fj;
            }
            result["layers"]["floors"] = floors_j;

            // Building-level infra
            if (max_level >= 4) {
                json elevators_j = json::array();
                for (auto& e : b->elevators) elevators_j.push_back(elevatorToJson(e));
                result["layers"]["elevators"] = elevators_j;

                json stairs_j = json::array();
                for (auto& s : b->stairwells)
                    stairs_j.push_back({{"id", s.id}, {"from", s.from_floor_id},
                                        {"to", s.to_floor_id},
                                        {"position", {s.position.x(), s.position.y(), s.position.z()}}});
                result["layers"]["stairwells"] = stairs_j;
            }
        }

        // L5: Sensors
        if (max_level >= 5 && !b->sensors.empty()) {
            json sensors_j = json::object();
            for (auto& [sid, s] : b->sensors)
                sensors_j[sid] = sensorToJson(s);
            result["layers"]["sensors"] = sensors_j;
        }

        // L6: Movement heatmaps
        if (max_level >= 6) {
            std::lock_guard<std::mutex> olock(osm_state.mtx);
            json heatmaps_j = json::object();
            for (auto& [key, hm] : osm_state.heatmaps) {
                if (hm.building_id == bid)
                    heatmaps_j[hm.floor_id] = hm.toJson();
            }
            if (!heatmaps_j.empty())
                result["layers"]["movement"] = heatmaps_j;
        }

        return crow::response{result.dump()};
    });

    // ════════════════════════════════════════════════════════════════════
    // MOVEMENT & OCCUPANCY ROUTES
    // ════════════════════════════════════════════════════════════════════

    // POST /movement/detection — record a movement detection event
    // Body: {"building_id":"..","floor_id":"..","x":..,"y":..}
    // or:   {"building_id":"..","floor_id":"..","zone_id":"..","count":N}
    CROW_ROUTE(app, "/movement/detection").methods("POST"_method)
    ([](const crow::request& req){
        auto j = json::parse(req.body);
        std::string bid = j["building_id"];
        std::string fid = j["floor_id"];

        uint64_t now = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count());

        std::lock_guard<std::mutex> lock(osm_state.mtx);
        std::string key = osm_state.heatmapKey(bid, fid);

        // Initialize heatmap if needed
        if (!osm_state.heatmaps.count(key)) {
            MovementHeatmap hm;
            hm.building_id = bid;
            hm.floor_id = fid;

            // Try to size from floor bounds
            float ox = -50.0f, oy = -50.0f, w = 100.0f, d = 100.0f;
            {
                std::lock_guard<std::mutex> wlock(world.mtx);
                auto* b = world.findBuilding(bid);
                if (b && b->floors.count(fid) && b->floors[fid].has_cloud) {
                    auto& cloud = b->floors[fid].cloud;
                    float minx = 1e9f, miny = 1e9f, maxx = -1e9f, maxy = -1e9f;
                    for (auto& p : cloud->points) {
                        minx = std::min(minx, p.x); miny = std::min(miny, p.y);
                        maxx = std::max(maxx, p.x); maxy = std::max(maxy, p.y);
                    }
                    ox = minx; oy = miny;
                    w = maxx - minx + 1.0f;
                    d = maxy - miny + 1.0f;
                }
            }
            hm.init(ox, oy, w, d, j.value("cell_size", 1.0f));
            hm.window_start = now;
            hm.window_end = now;
            osm_state.heatmaps[key] = std::move(hm);
        }

        auto& hm = osm_state.heatmaps[key];
        hm.window_end = now;

        // Point detection (camera/lidar based)
        if (j.contains("x") && j.contains("y")) {
            hm.addDetection(j["x"].get<float>(), j["y"].get<float>());
        }

        // Zone-level occupancy snapshot
        if (j.contains("zone_id") && j.contains("count")) {
            OccupancySnapshot snap;
            snap.zone_id = j["zone_id"];
            snap.floor_id = fid;
            snap.building_id = bid;
            snap.timestamp = now;
            snap.count = j["count"].get<int>();
            osm_state.addOccupancy(std::move(snap));
        }

        return crow::response(201, "recorded");
    });

    // POST /movement/batch — batch submit detections
    // Body: {"building_id":"..","floor_id":"..","detections":[[x,y],[x,y],...]}
    CROW_ROUTE(app, "/movement/batch").methods("POST"_method)
    ([](const crow::request& req){
        auto j = json::parse(req.body);
        std::string bid = j["building_id"];
        std::string fid = j["floor_id"];

        std::lock_guard<std::mutex> lock(osm_state.mtx);
        std::string key = osm_state.heatmapKey(bid, fid);

        uint64_t now = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count());

        if (!osm_state.heatmaps.count(key)) {
            MovementHeatmap hm;
            hm.building_id = bid;
            hm.floor_id = fid;
            hm.init(-50.0f, -50.0f, 100.0f, 100.0f, j.value("cell_size", 1.0f));
            hm.window_start = now;
            hm.window_end = now;
            osm_state.heatmaps[key] = std::move(hm);
        }

        auto& hm = osm_state.heatmaps[key];
        hm.window_end = now;

        int count = 0;
        for (auto& det : j["detections"]) {
            hm.addDetection(det[0].get<float>(), det[1].get<float>());
            count++;
        }

        return crow::response(200, "recorded " + std::to_string(count) + " detections");
    });

    // GET /movement/heatmap/<building_id>/<floor_id> — get current heatmap
    CROW_ROUTE(app, "/movement/heatmap/<str>/<str>")
    ([](const std::string& bid, const std::string& fid){
        std::lock_guard<std::mutex> lock(osm_state.mtx);
        std::string key = osm_state.heatmapKey(bid, fid);

        auto it = osm_state.heatmaps.find(key);
        if (it == osm_state.heatmaps.end())
            return crow::response(404, "no movement data for this floor");

        return crow::response{it->second.toJson().dump()};
    });

    // GET /movement/occupancy/<building_id> — get latest occupancy per zone
    CROW_ROUTE(app, "/movement/occupancy/<str>")
    ([](const std::string& bid){
        std::lock_guard<std::mutex> lock(osm_state.mtx);

        // Find latest occupancy snapshot per zone
        std::unordered_map<std::string, OccupancySnapshot> latest;
        for (auto& snap : osm_state.occupancy_history) {
            if (snap.building_id != bid) continue;
            std::string key = snap.floor_id + ":" + snap.zone_id;
            if (!latest.count(key) || snap.timestamp > latest[key].timestamp)
                latest[key] = snap;
        }

        json result = json::array();
        for (auto& [key, snap] : latest)
            result.push_back({
                {"zone_id", snap.zone_id}, {"floor_id", snap.floor_id},
                {"count", snap.count}, {"timestamp", snap.timestamp}
            });
        return crow::response{result.dump()};
    });

    // DELETE /movement/heatmap/<building_id>/<floor_id> — reset heatmap
    CROW_ROUTE(app, "/movement/heatmap/<str>/<str>").methods("DELETE"_method)
    ([](const std::string& bid, const std::string& fid){
        std::lock_guard<std::mutex> lock(osm_state.mtx);
        std::string key = osm_state.heatmapKey(bid, fid);
        osm_state.heatmaps.erase(key);
        return crow::response(200, "heatmap cleared");
    });

    app.port(8080).multithreaded().run();
}
