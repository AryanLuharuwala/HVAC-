#include <Eigen/Dense>
#include <Eigen/Geometry>
#include <pcl/point_types.h>
#include <pcl/point_cloud.h>
#include <pcl/kdtree/kdtree_flann.h>
#include <pcl/filters/voxel_grid.h>
#include <pcl/common/transforms.h>
#include <nlohmann/json.hpp>
#include "httplib.h"
#include <vector>
#include <deque>
#include <cmath>
#include <cstdint>
#include <algorithm>
#include <numeric>
#include <random>
#include <mutex>
#include <optional>
#include <string>
#include <sstream>
#include <fstream>

using json = nlohmann::json;

using Vec3  = Eigen::Vector3f;
using Vec3d = Eigen::Vector3d;
using Mat3  = Eigen::Matrix3f;
using Mat4  = Eigen::Matrix4f;
using Quat  = Eigen::Quaternionf;
using Iso3  = Eigen::Isometry3f;

// ════════════════════════════════════════════════════════════════════════════
// §1  IMU MODEL
// ════════════════════════════════════════════════════════════════════════════

struct IMUReading {
    uint64_t timestamp_us;    // microseconds
    Vec3 accel;               // m/s² in body frame
    Vec3 gyro;                // rad/s in body frame
};

struct IMUBias {
    Vec3 accel_bias = Vec3::Zero();
    Vec3 gyro_bias  = Vec3::Zero();
};

// Integrates IMU between keyframes (preintegration factor)
struct IMUPreintegration {
    Vec3 delta_position = Vec3::Zero();
    Vec3 delta_velocity = Vec3::Zero();
    Quat delta_rotation = Quat::Identity();
    double dt_sum = 0.0;

    // Covariance for the preintegrated measurement
    Eigen::Matrix<float, 9, 9> covariance = Eigen::Matrix<float, 9, 9>::Zero();

    // Noise parameters
    float accel_noise = 0.01f;   // m/s²/√Hz
    float gyro_noise  = 0.001f;  // rad/s/√Hz

    void integrate(const IMUReading& reading, const IMUBias& bias, float dt) {
        Vec3 corrected_accel = reading.accel - bias.accel_bias;
        Vec3 corrected_gyro  = reading.gyro  - bias.gyro_bias;

        // Rotation update (first-order)
        Vec3 angle_inc = corrected_gyro * dt;
        float angle = angle_inc.norm();
        Quat dq;
        if (angle > 1e-8f) {
            dq = Quat(Eigen::AngleAxisf(angle, angle_inc / angle));
        } else {
            dq = Quat::Identity();
        }

        // Position and velocity in the preintegrated frame
        Vec3 rotated_accel = delta_rotation * corrected_accel;
        delta_position += delta_velocity * dt + 0.5f * rotated_accel * dt * dt;
        delta_velocity += rotated_accel * dt;
        delta_rotation = (delta_rotation * dq).normalized();

        dt_sum += dt;

        // Propagate covariance (simplified diagonal noise)
        Eigen::Matrix<float, 9, 9> F = Eigen::Matrix<float, 9, 9>::Identity();
        // dp/dv
        F.block<3,3>(0,3) = Mat3::Identity() * dt;

        Eigen::Matrix<float, 9, 9> Q = Eigen::Matrix<float, 9, 9>::Zero();
        Q.block<3,3>(0,0) = Mat3::Identity() * accel_noise * accel_noise * dt;
        Q.block<3,3>(3,3) = Mat3::Identity() * accel_noise * accel_noise * dt;
        Q.block<3,3>(6,6) = Mat3::Identity() * gyro_noise * gyro_noise * dt;

        covariance = F * covariance * F.transpose() + Q;
    }

    void reset() {
        delta_position = Vec3::Zero();
        delta_velocity = Vec3::Zero();
        delta_rotation = Quat::Identity();
        dt_sum = 0.0;
        covariance.setZero();
    }
};

// ════════════════════════════════════════════════════════════════════════════
// §2  VOXELIZED TSDF (Truncated Signed Distance Function)
// ════════════════════════════════════════════════════════════════════════════

struct TSDFVoxel {
    float distance  = 0.0f;   // signed distance to nearest surface
    float weight    = 0.0f;   // integration weight (confidence)
    uint8_t r = 128, g = 128, b = 128;  // optional color
};

struct VoxelIndex {
    int x, y, z;
    bool operator==(const VoxelIndex& o) const { return x == o.x && y == o.y && z == o.z; }
};

struct VoxelIndexHash {
    size_t operator()(const VoxelIndex& v) const {
        size_t h = std::hash<int>{}(v.x);
        h ^= std::hash<int>{}(v.y) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= std::hash<int>{}(v.z) + 0x9e3779b9 + (h << 6) + (h >> 2);
        return h;
    }
};

class TSDFVolume {
public:
    float voxel_size;        // meters per voxel
    float truncation_dist;   // TSDF truncation distance
    float max_weight;        // clamp weight

    std::unordered_map<VoxelIndex, TSDFVoxel, VoxelIndexHash> voxels;

    TSDFVolume(float voxel_size = 0.05f, float truncation_dist = 0.15f, float max_weight = 100.0f)
        : voxel_size(voxel_size), truncation_dist(truncation_dist), max_weight(max_weight) {}

    VoxelIndex worldToVoxel(const Vec3& p) const {
        return {
            static_cast<int>(std::floor(p.x() / voxel_size)),
            static_cast<int>(std::floor(p.y() / voxel_size)),
            static_cast<int>(std::floor(p.z() / voxel_size))
        };
    }

    Vec3 voxelToWorld(const VoxelIndex& vi) const {
        return Vec3(
            (vi.x + 0.5f) * voxel_size,
            (vi.y + 0.5f) * voxel_size,
            (vi.z + 0.5f) * voxel_size
        );
    }

    // Integrate a depth observation from a known pose
    // For each point, update voxels along the ray from sensor to point
    void integrate(const pcl::PointCloud<pcl::PointXYZ>& cloud,
                   const Iso3& sensor_pose)
    {
        Vec3 origin = sensor_pose.translation();

        for (auto& pt : cloud.points) {
            Vec3 world_pt = sensor_pose * Vec3(pt.x, pt.y, pt.z);
            Vec3 ray = world_pt - origin;
            float depth = ray.norm();
            if (depth < 0.01f) continue;

            Vec3 ray_dir = ray / depth;

            // Walk along the ray near the surface
            float start = std::max(0.0f, depth - truncation_dist);
            float end   = depth + truncation_dist;
            float step  = voxel_size * 0.5f;

            for (float t = start; t <= end; t += step) {
                Vec3 sample = origin + ray_dir * t;
                VoxelIndex vi = worldToVoxel(sample);
                TSDFVoxel& voxel = voxels[vi];

                float sdf = depth - t;  // positive = in front of surface, negative = behind
                float tsdf = std::max(-1.0f, std::min(1.0f, sdf / truncation_dist));

                // Running weighted average
                float old_w = voxel.weight;
                float new_w = std::min(old_w + 1.0f, max_weight);
                voxel.distance = (voxel.distance * old_w + tsdf) / new_w;
                voxel.weight = new_w;
            }
        }
    }

    // Extract zero-crossing surface points from the TSDF
    void extractSurface(pcl::PointCloud<pcl::PointXYZ>& out, float weight_thresh = 5.0f) const {
        for (auto& [vi, voxel] : voxels) {
            if (voxel.weight < weight_thresh) continue;
            if (std::abs(voxel.distance) < 0.5f) {  // near zero-crossing
                Vec3 p = voxelToWorld(vi);
                out.push_back(pcl::PointXYZ(p.x(), p.y(), p.z()));
            }
        }
    }
};

// ════════════════════════════════════════════════════════════════════════════
// §3  NDT (Normal Distributions Transform) REGISTRATION
// ════════════════════════════════════════════════════════════════════════════

// Each NDT cell stores a Gaussian distribution of the points within it
struct NDTCell {
    Vec3 mean = Vec3::Zero();
    Mat3 covariance = Mat3::Zero();
    Mat3 inv_covariance = Mat3::Zero();
    int count = 0;
    bool valid = false;

    void compute() {
        if (count < 5) { valid = false; return; }
        // inv_covariance is used for the NDT score
        float det = covariance.determinant();
        if (det < 1e-6f) { valid = false; return; }
        inv_covariance = covariance.inverse();
        valid = true;
    }
};

class NDTMap {
public:
    float cell_size;
    std::unordered_map<VoxelIndex, NDTCell, VoxelIndexHash> cells;

    NDTMap(float cell_size = 1.0f) : cell_size(cell_size) {}

    VoxelIndex pointToCell(const Vec3& p) const {
        return {
            static_cast<int>(std::floor(p.x() / cell_size)),
            static_cast<int>(std::floor(p.y() / cell_size)),
            static_cast<int>(std::floor(p.z() / cell_size))
        };
    }

    // Build NDT from a point cloud
    void build(const pcl::PointCloud<pcl::PointXYZ>& cloud) {
        cells.clear();

        // Accumulate points per cell
        struct Accumulator { Vec3 sum = Vec3::Zero(); std::vector<Vec3> pts; };
        std::unordered_map<VoxelIndex, Accumulator, VoxelIndexHash> accum;

        for (auto& pt : cloud.points) {
            Vec3 p(pt.x, pt.y, pt.z);
            VoxelIndex vi = pointToCell(p);
            accum[vi].sum += p;
            accum[vi].pts.push_back(p);
        }

        for (auto& [vi, acc] : accum) {
            NDTCell& cell = cells[vi];
            cell.count = static_cast<int>(acc.pts.size());
            cell.mean = acc.sum / static_cast<float>(cell.count);

            // Compute covariance
            Mat3 cov = Mat3::Zero();
            for (auto& p : acc.pts) {
                Vec3 d = p - cell.mean;
                cov += d * d.transpose();
            }
            cell.covariance = cov / static_cast<float>(cell.count - 1);
            cell.compute();
        }
    }

    // Compute NDT score: how well a transformed point set fits this map
    // Returns negative log-likelihood (lower = better fit)
    float score(const pcl::PointCloud<pcl::PointXYZ>& cloud, const Iso3& transform) const {
        float total = 0.0f;
        int hits = 0;

        for (auto& pt : cloud.points) {
            Vec3 p = transform * Vec3(pt.x, pt.y, pt.z);
            VoxelIndex vi = pointToCell(p);
            auto it = cells.find(vi);
            if (it == cells.end() || !it->second.valid) continue;

            Vec3 d = p - it->second.mean;
            float exponent = -0.5f * d.transpose() * it->second.inv_covariance * d;
            total += exponent;
            hits++;
        }

        return (hits > 0) ? -total / static_cast<float>(hits) : 1e6f;
    }

    // NDT registration: find transform that aligns scan to this map
    // Uses Newton-style gradient descent on the NDT score
    struct RegistrationResult {
        Iso3  transform = Iso3::Identity();
        float score = 1e6f;
        int   iterations = 0;
        bool  converged = false;
    };

    RegistrationResult align(const pcl::PointCloud<pcl::PointXYZ>& scan,
                             const Iso3& initial_guess,
                             int max_iterations = 30,
                             float convergence_thresh = 1e-4f) const
    {
        RegistrationResult result;
        result.transform = initial_guess;

        // 6-DOF parameter vector: [tx, ty, tz, rx, ry, rz]
        Eigen::Matrix<float, 6, 1> params;
        params.head<3>() = initial_guess.translation();
        Eigen::AngleAxisf aa(initial_guess.rotation());
        params.tail<3>() = aa.axis() * aa.angle();

        float prev_score = 1e9f;

        for (int iter = 0; iter < max_iterations; ++iter) {
            // Build current transform from params
            Iso3 T = Iso3::Identity();
            T.translation() = params.head<3>();
            Vec3 rvec = params.tail<3>();
            float angle = rvec.norm();
            if (angle > 1e-8f)
                T.linear() = Eigen::AngleAxisf(angle, rvec / angle).toRotationMatrix();

            // Compute score and numerical gradient
            float current_score = score(scan, T);

            if (std::abs(prev_score - current_score) < convergence_thresh) {
                result.converged = true;
                result.transform = T;
                result.score = current_score;
                result.iterations = iter;
                return result;
            }

            // Numerical gradient (central differences)
            Eigen::Matrix<float, 6, 1> gradient;
            float eps = 1e-3f;

            for (int d = 0; d < 6; ++d) {
                Eigen::Matrix<float, 6, 1> p_plus = params, p_minus = params;
                p_plus[d]  += eps;
                p_minus[d] -= eps;

                Iso3 T_plus = Iso3::Identity();
                T_plus.translation() = p_plus.head<3>();
                Vec3 rv_plus = p_plus.tail<3>();
                float a_plus = rv_plus.norm();
                if (a_plus > 1e-8f)
                    T_plus.linear() = Eigen::AngleAxisf(a_plus, rv_plus / a_plus).toRotationMatrix();

                Iso3 T_minus = Iso3::Identity();
                T_minus.translation() = p_minus.head<3>();
                Vec3 rv_minus = p_minus.tail<3>();
                float a_minus = rv_minus.norm();
                if (a_minus > 1e-8f)
                    T_minus.linear() = Eigen::AngleAxisf(a_minus, rv_minus / a_minus).toRotationMatrix();

                gradient[d] = (score(scan, T_plus) - score(scan, T_minus)) / (2.0f * eps);
            }

            // Step size with simple line search
            float step = 0.1f;
            params -= step * gradient;
            prev_score = current_score;
            result.iterations = iter + 1;
        }

        // Final transform
        result.transform = Iso3::Identity();
        result.transform.translation() = params.head<3>();
        Vec3 rvec = params.tail<3>();
        float angle = rvec.norm();
        if (angle > 1e-8f)
            result.transform.linear() = Eigen::AngleAxisf(angle, rvec / angle).toRotationMatrix();
        result.score = score(scan, result.transform);

        return result;
    }
};

// ════════════════════════════════════════════════════════════════════════════
// §4  ICP (Iterative Closest Point)
// ════════════════════════════════════════════════════════════════════════════

struct ICPResult {
    Iso3  transform = Iso3::Identity();
    float fitness = 0.0f;       // fraction of inlier correspondences
    float rmse = 1e6f;          // root mean squared error of inliers
    int   iterations = 0;
    bool  converged = false;
};

class ICPRegistration {
public:
    float max_correspondence_dist = 2.0f;    // max distance for a point pair
    float convergence_thresh = 1e-6f;        // transform change threshold
    int   max_iterations = 50;

    // Point-to-point ICP using SVD
    ICPResult align(const pcl::PointCloud<pcl::PointXYZ>& source,
                    const pcl::PointCloud<pcl::PointXYZ>& target,
                    const Iso3& initial_guess) const
    {
        ICPResult result;
        result.transform = initial_guess;

        // Build KD-tree for target
        pcl::KdTreeFLANN<pcl::PointXYZ> tree;
        auto target_ptr = pcl::PointCloud<pcl::PointXYZ>::Ptr(
            new pcl::PointCloud<pcl::PointXYZ>(target));
        tree.setInputCloud(target_ptr);

        Iso3 T = initial_guess;
        std::vector<int> nn_idx(1);
        std::vector<float> nn_dist(1);

        for (int iter = 0; iter < max_iterations; ++iter) {
            // Find correspondences
            std::vector<Vec3> src_corr, tgt_corr;

            for (auto& pt : source.points) {
                Vec3 p = T * Vec3(pt.x, pt.y, pt.z);
                pcl::PointXYZ query(p.x(), p.y(), p.z());

                if (tree.nearestKSearch(query, 1, nn_idx, nn_dist) > 0) {
                    if (nn_dist[0] <= max_correspondence_dist * max_correspondence_dist) {
                        src_corr.push_back(p);
                        auto& tpt = target.points[nn_idx[0]];
                        tgt_corr.push_back(Vec3(tpt.x, tpt.y, tpt.z));
                    }
                }
            }

            if (src_corr.size() < 10) break;

            // Compute centroids
            Vec3 src_centroid = Vec3::Zero();
            Vec3 tgt_centroid = Vec3::Zero();
            for (size_t i = 0; i < src_corr.size(); ++i) {
                src_centroid += src_corr[i];
                tgt_centroid += tgt_corr[i];
            }
            src_centroid /= static_cast<float>(src_corr.size());
            tgt_centroid /= static_cast<float>(tgt_corr.size());

            // Cross-covariance matrix
            Mat3 H = Mat3::Zero();
            for (size_t i = 0; i < src_corr.size(); ++i) {
                H += (src_corr[i] - src_centroid) * (tgt_corr[i] - tgt_centroid).transpose();
            }

            // SVD to find optimal rotation
            Eigen::JacobiSVD<Mat3> svd(H, Eigen::ComputeFullU | Eigen::ComputeFullV);
            Mat3 R = svd.matrixV() * svd.matrixU().transpose();

            // Ensure proper rotation (det = +1)
            if (R.determinant() < 0) {
                Eigen::Matrix3f V = svd.matrixV();
                V.col(2) *= -1;
                R = V * svd.matrixU().transpose();
            }

            Vec3 t = tgt_centroid - R * src_centroid;

            // Build incremental transform
            Iso3 dT = Iso3::Identity();
            dT.linear() = R;
            dT.translation() = t;

            // Check convergence
            Vec3 dt = dT.translation();
            Eigen::AngleAxisf daa(dT.rotation());
            float change = dt.norm() + std::abs(daa.angle());

            // Apply incremental on top of current
            // The incremental dT maps current source positions (already transformed by T)
            // to target. So new T = dT * T
            T = dT * T;
            result.iterations = iter + 1;

            if (change < convergence_thresh) {
                result.converged = true;
                break;
            }
        }

        // Compute fitness and RMSE
        float total_err = 0.0f;
        int inliers = 0;
        for (auto& pt : source.points) {
            Vec3 p = T * Vec3(pt.x, pt.y, pt.z);
            pcl::PointXYZ query(p.x(), p.y(), p.z());
            if (tree.nearestKSearch(query, 1, nn_idx, nn_dist) > 0) {
                if (nn_dist[0] <= max_correspondence_dist * max_correspondence_dist) {
                    total_err += nn_dist[0];
                    inliers++;
                }
            }
        }

        result.transform = T;
        result.fitness = static_cast<float>(inliers) / static_cast<float>(source.points.size());
        result.rmse = (inliers > 0) ? std::sqrt(total_err / inliers) : 1e6f;

        return result;
    }
};

// ════════════════════════════════════════════════════════════════════════════
// §5  SPATIAL INDEX FOR FAST MAP LOOKUP (Voxel Hash)
// ════════════════════════════════════════════════════════════════════════════

// Fast spatial index: hash map of voxels, each holding a local point cloud
// Used for quick submap retrieval during localization
class SpatialIndex {
public:
    float cell_size;

    std::unordered_map<VoxelIndex, pcl::PointCloud<pcl::PointXYZ>::Ptr, VoxelIndexHash> cells;
    std::unordered_map<VoxelIndex, pcl::KdTreeFLANN<pcl::PointXYZ>::Ptr, VoxelIndexHash> trees;

    SpatialIndex(float cell_size = 10.0f) : cell_size(cell_size) {}

    VoxelIndex positionToCell(const Vec3& p) const {
        return {
            static_cast<int>(std::floor(p.x() / cell_size)),
            static_cast<int>(std::floor(p.y() / cell_size)),
            static_cast<int>(std::floor(p.z() / cell_size))
        };
    }

    void insert(const pcl::PointCloud<pcl::PointXYZ>& cloud) {
        for (auto& pt : cloud.points) {
            Vec3 p(pt.x, pt.y, pt.z);
            VoxelIndex vi = positionToCell(p);

            if (!cells.count(vi)) {
                cells[vi] = pcl::PointCloud<pcl::PointXYZ>::Ptr(
                    new pcl::PointCloud<pcl::PointXYZ>);
            }
            cells[vi]->push_back(pt);
        }
    }

    // Build KD-trees for each cell (call after all inserts)
    void buildTrees() {
        for (auto& [vi, cloud] : cells) {
            if (cloud->size() < 10) continue;
            auto tree = pcl::KdTreeFLANN<pcl::PointXYZ>::Ptr(
                new pcl::KdTreeFLANN<pcl::PointXYZ>);
            tree->setInputCloud(cloud);
            trees[vi] = tree;
        }
    }

    // Get local submap around a position (neighboring cells)
    pcl::PointCloud<pcl::PointXYZ>::Ptr getLocalMap(const Vec3& position, int radius = 1) const {
        auto result = pcl::PointCloud<pcl::PointXYZ>::Ptr(
            new pcl::PointCloud<pcl::PointXYZ>);

        VoxelIndex center = positionToCell(position);
        for (int dx = -radius; dx <= radius; ++dx)
            for (int dy = -radius; dy <= radius; ++dy)
                for (int dz = -radius; dz <= radius; ++dz) {
                    VoxelIndex vi{center.x + dx, center.y + dy, center.z + dz};
                    auto it = cells.find(vi);
                    if (it != cells.end())
                        *result += *(it->second);
                }

        return result;
    }
};

// ════════════════════════════════════════════════════════════════════════════
// §6  LOOP CLOSURE DETECTION
// ════════════════════════════════════════════════════════════════════════════

// Simple scan context: discretize a scan into a 2D descriptor (ring × sector)
// Two scans with similar descriptors likely overlap
struct ScanContext {
    static constexpr int NUM_RINGS   = 20;
    static constexpr int NUM_SECTORS = 60;

    Eigen::Matrix<float, NUM_RINGS, NUM_SECTORS> descriptor;
    float max_range;

    ScanContext() : max_range(50.0f) { descriptor.setZero(); }

    void compute(const pcl::PointCloud<pcl::PointXYZ>& cloud, const Vec3& origin) {
        descriptor.setZero();

        for (auto& pt : cloud.points) {
            Vec3 p(pt.x - origin.x(), pt.y - origin.y(), pt.z - origin.z());
            float range = p.head<2>().norm();  // 2D range (x,y)
            float angle = std::atan2(p.y(), p.x()) + M_PI;  // 0 to 2π

            int ring = static_cast<int>((range / max_range) * NUM_RINGS);
            int sector = static_cast<int>((angle / (2.0f * M_PI)) * NUM_SECTORS);

            ring   = std::clamp(ring, 0, NUM_RINGS - 1);
            sector = std::clamp(sector, 0, NUM_SECTORS - 1);

            // Max height in each bin
            descriptor(ring, sector) = std::max(descriptor(ring, sector), p.z());
        }
    }

    // Distance between two scan contexts (column-shifted cosine distance)
    float distance(const ScanContext& other) const {
        float best = 1e9f;

        for (int shift = 0; shift < NUM_SECTORS; ++shift) {
            float dist = 0.0f;
            int valid_cols = 0;

            for (int s = 0; s < NUM_SECTORS; ++s) {
                int s2 = (s + shift) % NUM_SECTORS;
                Eigen::VectorXf col_a = descriptor.col(s);
                Eigen::VectorXf col_b = other.descriptor.col(s2);

                float norm_a = col_a.norm();
                float norm_b = col_b.norm();
                if (norm_a < 1e-6f || norm_b < 1e-6f) continue;

                float cosine = col_a.dot(col_b) / (norm_a * norm_b);
                dist += 1.0f - cosine;
                valid_cols++;
            }

            if (valid_cols > 0) {
                dist /= valid_cols;
                best = std::min(best, dist);
            }
        }

        return best;
    }
};

struct KeyframeDescriptor {
    uint64_t id;
    Vec3 position;
    Iso3 pose;
    ScanContext context;
};

class LoopDetector {
public:
    float distance_threshold = 0.15f;   // scan context distance threshold
    float min_loop_distance  = 10.0f;   // minimum spatial distance between loop candidates

    std::vector<KeyframeDescriptor> keyframes;

    void addKeyframe(uint64_t id, const Iso3& pose,
                     const pcl::PointCloud<pcl::PointXYZ>& cloud) {
        KeyframeDescriptor kf;
        kf.id = id;
        kf.position = pose.translation();
        kf.pose = pose;
        kf.context.compute(cloud, kf.position);
        keyframes.push_back(std::move(kf));
    }

    struct LoopCandidate {
        uint64_t query_id;
        uint64_t match_id;
        float sc_distance;
        float spatial_distance;
    };

    // Find loop closure candidates for the most recent keyframe
    std::vector<LoopCandidate> detect() const {
        std::vector<LoopCandidate> candidates;
        if (keyframes.size() < 2) return candidates;

        const auto& latest = keyframes.back();

        for (size_t i = 0; i < keyframes.size() - 1; ++i) {
            float spatial_dist = (latest.position - keyframes[i].position).norm();

            // Must be far enough in trajectory (not just neighboring frames)
            if (spatial_dist < min_loop_distance) continue;

            float sc_dist = latest.context.distance(keyframes[i].context);
            if (sc_dist < distance_threshold) {
                candidates.push_back({
                    latest.id, keyframes[i].id, sc_dist, spatial_dist
                });
            }
        }

        // Sort by scan context distance (best match first)
        std::sort(candidates.begin(), candidates.end(),
            [](const LoopCandidate& a, const LoopCandidate& b) {
                return a.sc_distance < b.sc_distance;
            });

        return candidates;
    }
};

// ════════════════════════════════════════════════════════════════════════════
// §7  POSE GRAPH (for factor graph optimization backend)
// ════════════════════════════════════════════════════════════════════════════

struct PoseNode {
    uint64_t id;
    Iso3 pose;
    bool fixed = false;   // anchor nodes (e.g., first pose)
};

struct PoseEdge {
    uint64_t from;
    uint64_t to;
    Iso3 measurement;                         // relative transform (from → to)
    Eigen::Matrix<float, 6, 6> information;   // inverse covariance (confidence)

    enum Type { ODOMETRY, LOOP_CLOSURE, IMU };
    Type type = ODOMETRY;
};

class PoseGraph {
public:
    std::vector<PoseNode> nodes;
    std::vector<PoseEdge> edges;

    void addNode(uint64_t id, const Iso3& pose, bool fixed = false) {
        nodes.push_back({id, pose, fixed});
    }

    void addEdge(uint64_t from, uint64_t to, const Iso3& measurement,
                 const Eigen::Matrix<float, 6, 6>& info, PoseEdge::Type type = PoseEdge::ODOMETRY) {
        edges.push_back({from, to, measurement, info, type});
    }

    // Gauss-Newton optimization (one iteration)
    // Minimizes sum of squared errors of edge constraints
    // In production: use g2o or Ceres. This is a reference implementation.
    void optimizeStep() {
        if (nodes.size() < 2) return;

        int n = static_cast<int>(nodes.size());
        // 6 DOF per node
        Eigen::MatrixXf H = Eigen::MatrixXf::Zero(n * 6, n * 6);
        Eigen::VectorXf b = Eigen::VectorXf::Zero(n * 6);

        // Index lookup
        std::unordered_map<uint64_t, int> id_to_idx;
        for (int i = 0; i < n; ++i)
            id_to_idx[nodes[i].id] = i;

        for (auto& edge : edges) {
            auto it_i = id_to_idx.find(edge.from);
            auto it_j = id_to_idx.find(edge.to);
            if (it_i == id_to_idx.end() || it_j == id_to_idx.end()) continue;

            int i = it_i->second;
            int j = it_j->second;

            // Error: difference between predicted and measured relative transform
            Iso3 T_i = nodes[i].pose;
            Iso3 T_j = nodes[j].pose;
            Iso3 T_ij_predicted = T_i.inverse() * T_j;
            Iso3 T_ij_measured  = edge.measurement;
            Iso3 error_T = T_ij_measured.inverse() * T_ij_predicted;

            // Linearized error (translation + axis-angle)
            Eigen::Matrix<float, 6, 1> error;
            error.head<3>() = error_T.translation();
            Eigen::AngleAxisf aa(error_T.rotation());
            error.tail<3>() = aa.axis() * aa.angle();

            // Jacobians (simplified: identity blocks)
            Eigen::Matrix<float, 6, 6> Ji = -Eigen::Matrix<float, 6, 6>::Identity();
            Eigen::Matrix<float, 6, 6> Jj =  Eigen::Matrix<float, 6, 6>::Identity();

            // Accumulate
            H.block<6,6>(i*6, i*6) += Ji.transpose() * edge.information * Ji;
            H.block<6,6>(i*6, j*6) += Ji.transpose() * edge.information * Jj;
            H.block<6,6>(j*6, i*6) += Jj.transpose() * edge.information * Ji;
            H.block<6,6>(j*6, j*6) += Jj.transpose() * edge.information * Jj;

            b.segment<6>(i*6) += Ji.transpose() * edge.information * error;
            b.segment<6>(j*6) += Jj.transpose() * edge.information * error;
        }

        // Fix anchored nodes (large diagonal)
        for (int i = 0; i < n; ++i) {
            if (nodes[i].fixed)
                H.block<6,6>(i*6, i*6) += Eigen::Matrix<float,6,6>::Identity() * 1e10f;
        }

        // Solve H * dx = -b
        Eigen::VectorXf dx = H.ldlt().solve(-b);

        // Apply updates
        for (int i = 0; i < n; ++i) {
            if (nodes[i].fixed) continue;

            Vec3 dt = dx.segment<3>(i*6);
            Vec3 dr = dx.segment<3>(i*6 + 3);

            nodes[i].pose.translation() += dt;
            float angle = dr.norm();
            if (angle > 1e-8f)
                nodes[i].pose.linear() =
                    Eigen::AngleAxisf(angle, dr / angle).toRotationMatrix() *
                    nodes[i].pose.linear();
        }
    }

    void optimize(int iterations = 10) {
        for (int i = 0; i < iterations; ++i)
            optimizeStep();
    }
};

// ════════════════════════════════════════════════════════════════════════════
// §8  MASt3R VISUAL RELOCALIZATION CLIENT
// ════════════════════════════════════════════════════════════════════════════

// Calls the MASt3R Python microservice (mast3r_service.py) over HTTP.
// Used when geometric relocalization fails (symmetric/featureless environments).
// Also used for image retrieval-based localization — the service's retrieval
// model (ASMK) finds the best matching reference without brute-force.

// ── Base64 encoding (for image payloads) ────────────────────────────────────

static const char B64_TABLE[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64Encode(const uint8_t* data, size_t len) {
    std::string out;
    out.reserve(((len + 2) / 3) * 4);

    for (size_t i = 0; i < len; i += 3) {
        uint32_t n = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < len) n |= static_cast<uint32_t>(data[i + 1]) << 8;
        if (i + 2 < len) n |= static_cast<uint32_t>(data[i + 2]);

        out.push_back(B64_TABLE[(n >> 18) & 0x3F]);
        out.push_back(B64_TABLE[(n >> 12) & 0x3F]);
        out.push_back((i + 1 < len) ? B64_TABLE[(n >> 6) & 0x3F] : '=');
        out.push_back((i + 2 < len) ? B64_TABLE[n & 0x3F] : '=');
    }
    return out;
}

// ── Camera image representation ─────────────────────────────────────────────

struct CameraImage {
    std::vector<uint8_t> data;   // raw RGB pixels (H*W*3)
    int width = 0;
    int height = 0;
    uint64_t timestamp_us = 0;

    bool empty() const { return data.empty(); }

    // Encode as minimal PPM, then base64 (universally decodable, no external deps)
    std::string toBase64PPM() const {
        if (empty()) return "";
        std::ostringstream ppm;
        ppm << "P6\n" << width << " " << height << "\n255\n";
        ppm.write(reinterpret_cast<const char*>(data.data()), data.size());
        std::string raw = ppm.str();
        return base64Encode(reinterpret_cast<const uint8_t*>(raw.data()), raw.size());
    }
};

// ── Visual reference image (stored locally for the map DB) ──────────────────

struct VisualReference {
    std::string id;
    CameraImage image;
    Iso3 pose;             // world-from-camera
    Vec3 position;         // translation only (for spatial filtering)
    bool registered = false;  // whether it's been sent to the MASt3R service
};

// ── Camera intrinsics ───────────────────────────────────────────────────────

struct CameraIntrinsics {
    float fx = 500.0f;
    float fy = 500.0f;
    float cx = 320.0f;
    float cy = 240.0f;
    int width = 640;
    int height = 480;
};

// ── MASt3R client ───────────────────────────────────────────────────────────

struct MASt3RRelocResult {
    bool success = false;
    Iso3 pose = Iso3::Identity();
    float inlier_ratio = 0.0f;
    std::string matched_reference;
    int num_matches = 0;
    int elapsed_ms = 0;
};

struct MASt3RMatchResult {
    int num_matches = 0;
    std::vector<Vec2> matches_image1;    // 2D keypoints in image 1
    std::vector<Vec2> matches_image2;    // 2D keypoints in image 2
    int elapsed_ms = 0;
};

class MASt3RClient {
public:
    std::string host = "localhost";
    int port = 8090;

    // Visual reference database (local copy — also registered with service)
    std::vector<VisualReference> references;
    std::mutex ref_mtx;

    bool isAvailable() const {
        httplib::Client cli(host, port);
        cli.set_connection_timeout(2);
        auto res = cli.Get("/health");
        return res && res->status == 200;
    }

    // ── Register a reference image ──────────────────────────────────────

    bool registerReference(const VisualReference& ref) {
        httplib::Client cli(host, port);
        cli.set_connection_timeout(10);
        cli.set_read_timeout(30);

        // Build pose as 16 floats (row-major 4x4)
        Mat4 pose_mat = ref.pose.matrix();
        json pose_arr = json::array();
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c)
                pose_arr.push_back(pose_mat(r, c));

        json body = {
            {"image_id", ref.id},
            {"image", {
                {"data", ref.image.toBase64PPM()},
                {"width", ref.image.width},
                {"height", ref.image.height}
            }},
            {"pose", pose_arr}
        };

        auto res = cli.Post("/register", body.dump(), "application/json");
        if (!res || res->status != 200) return false;

        // Store locally too
        {
            std::lock_guard<std::mutex> lock(ref_mtx);
            // Remove if duplicate ID
            references.erase(
                std::remove_if(references.begin(), references.end(),
                    [&](const VisualReference& r) { return r.id == ref.id; }),
                references.end());
            VisualReference copy = ref;
            copy.registered = true;
            references.push_back(std::move(copy));
        }

        return true;
    }

    // ── Run relocalization ──────────────────────────────────────────────
    // Sends query image to MASt3R service which matches against reference DB.
    // The service uses its retrieval model (ASMK) to find best candidates,
    // then runs dense matching + PnP/Procrustes to estimate pose.

    MASt3RRelocResult relocalize(const CameraImage& query,
                                 const Vec3& hint_position,
                                 float hint_radius = 50.0f) const
    {
        MASt3RRelocResult result;

        httplib::Client cli(host, port);
        cli.set_connection_timeout(10);
        cli.set_read_timeout(60);   // MASt3R inference can be slow

        json body = {
            {"query_image", {
                {"data", query.toBase64PPM()},
                {"width", query.width},
                {"height", query.height}
            }},
            {"hint_x", hint_position.x()},
            {"hint_y", hint_position.y()},
            {"hint_z", hint_position.z()},
            {"hint_radius", hint_radius}
        };

        auto res = cli.Post("/relocalize", body.dump(), "application/json");
        if (!res || res->status != 200) return result;

        auto j = json::parse(res->body, nullptr, false);
        if (j.is_discarded()) return result;

        result.success = j.value("success", false);
        result.elapsed_ms = j.value("elapsed_ms", 0);
        result.inlier_ratio = j.value("inlier_ratio", 0.0f);
        result.matched_reference = j.value("matched_reference", "");
        result.num_matches = j.value("num_matches", 0);

        if (result.success && j.contains("pose")) {
            auto pose_arr = j["pose"];
            if (pose_arr.size() == 16) {
                Mat4 mat;
                for (int i = 0; i < 16; ++i)
                    mat(i / 4, i % 4) = pose_arr[i].get<float>();
                result.pose = Iso3::Identity();
                result.pose.linear() = mat.block<3,3>(0,0);
                result.pose.translation() = mat.block<3,1>(0,3);
            }
        }

        return result;
    }

    // ── Pairwise matching (for loop closure verification) ───────────────

    MASt3RMatchResult match(const CameraImage& img1, const CameraImage& img2) const {
        MASt3RMatchResult result;

        httplib::Client cli(host, port);
        cli.set_connection_timeout(10);
        cli.set_read_timeout(30);

        json body = {
            {"image1", {{"data", img1.toBase64PPM()}, {"width", img1.width}, {"height", img1.height}}},
            {"image2", {{"data", img2.toBase64PPM()}, {"width", img2.width}, {"height", img2.height}}}
        };

        auto res = cli.Post("/match", body.dump(), "application/json");
        if (!res || res->status != 200) return result;

        auto j = json::parse(res->body, nullptr, false);
        if (j.is_discarded()) return result;

        result.num_matches = j.value("num_matches", 0);
        result.elapsed_ms = j.value("elapsed_ms", 0);

        if (j.contains("matches_image1")) {
            for (auto& pt : j["matches_image1"])
                result.matches_image1.push_back(Vec2(pt[0].get<float>(), pt[1].get<float>()));
        }
        if (j.contains("matches_image2")) {
            for (auto& pt : j["matches_image2"])
                result.matches_image2.push_back(Vec2(pt[0].get<float>(), pt[1].get<float>()));
        }

        return result;
    }

    // ── Bulk register references from a trajectory ──────────────────────

    int registerTrajectory(const std::vector<VisualReference>& refs, int stride = 5) {
        int registered = 0;
        for (size_t i = 0; i < refs.size(); i += stride) {
            if (registerReference(refs[i]))
                registered++;
        }
        return registered;
    }
};

// ════════════════════════════════════════════════════════════════════════════
// §9  LOCALIZER — MAIN PIPELINE
// ════════════════════════════════════════════════════════════════════════════

// Fuses IMU + LiDAR against a known map for GPS-denied localization
//
// Pipeline per frame:
//   1. IMU preintegration → predict pose
//   2. Downsample incoming scan
//   3. Get local submap from spatial index
//   4. NDT registration (scan vs submap) → refine pose
//   5. ICP refinement (optional, for fine alignment)
//   6. Check fitness → accept or reject
//   7. Periodically: scan context for loop detection
//   8. On loop closure: add edge to pose graph, optimize

enum class LocalizerState : uint8_t {
    UNINITIALIZED,
    TRACKING,
    LOST,
    RELOCALIZATION
};

struct LocalizerConfig {
    // Downsampling
    float scan_voxel_size       = 0.1f;    // voxel grid leaf size for incoming scans
    float map_voxel_size        = 0.2f;    // voxel grid leaf size for map submaps

    // NDT
    float ndt_cell_size         = 1.0f;
    int   ndt_max_iterations    = 30;
    float ndt_convergence       = 1e-4f;

    // ICP
    float icp_max_corr_dist     = 1.0f;
    int   icp_max_iterations    = 20;
    float icp_convergence       = 1e-6f;

    // Fitness
    float min_fitness           = 0.3f;    // min ICP fitness to accept
    float max_rmse              = 0.5f;    // max RMSE to accept

    // Spatial index
    float spatial_cell_size     = 10.0f;

    // Loop closure
    int   keyframe_interval     = 10;      // frames between keyframes
    float loop_sc_threshold     = 0.15f;
    float loop_min_distance     = 10.0f;

    // Recovery
    int   lost_frame_threshold  = 5;       // frames before declaring LOST
    int   reloc_attempts        = 8;       // random guesses for global relocalization
    float reloc_radius          = 20.0f;   // search radius for relocalization

    // MASt3R visual relocalization
    bool  use_mast3r            = true;    // try visual reloc before geometric
    std::string mast3r_host     = "localhost";
    int   mast3r_port           = 8090;
    float mast3r_min_inliers    = 0.25f;   // min inlier ratio to accept visual pose
    float mast3r_hint_radius    = 50.0f;   // spatial search radius for references
    int   visual_ref_stride     = 10;      // register every Nth keyframe as visual reference

    // Camera (for visual relocalization)
    CameraIntrinsics camera;
};

class Localizer {
public:
    LocalizerConfig config;
    LocalizerState  state = LocalizerState::UNINITIALIZED;

    // Current estimate
    Iso3 pose = Iso3::Identity();
    Vec3 velocity = Vec3::Zero();

    // Map representations
    SpatialIndex spatial_index;
    NDTMap       ndt_map;
    ICPRegistration icp;

    // IMU
    IMUPreintegration imu_preint;
    IMUBias imu_bias;

    // Pose graph
    PoseGraph pose_graph;
    LoopDetector loop_detector;
    uint64_t frame_id = 0;
    uint64_t keyframe_counter = 0;

    // Tracking quality
    int consecutive_failures = 0;

    // MASt3R visual relocalization
    MASt3RClient mast3r;
    CameraImage last_camera_frame;     // most recent camera image
    bool mast3r_available = false;     // set on init after health check

    std::mutex mtx;

    Localizer() : spatial_index(10.0f), ndt_map(1.0f) {}

    // ── Initialize with known map ───────────────────────────────────────

    void setMap(const pcl::PointCloud<pcl::PointXYZ>& map) {
        std::lock_guard<std::mutex> lock(mtx);

        // Build spatial index
        spatial_index = SpatialIndex(config.spatial_cell_size);
        spatial_index.insert(map);
        spatial_index.buildTrees();

        // Build NDT
        ndt_map = NDTMap(config.ndt_cell_size);
        ndt_map.build(map);

        // Initialize MASt3R client
        mast3r.host = config.mast3r_host;
        mast3r.port = config.mast3r_port;
        if (config.use_mast3r)
            mast3r_available = mast3r.isAvailable();

        state = LocalizerState::TRACKING;
    }

    void setInitialPose(const Iso3& initial_pose) {
        std::lock_guard<std::mutex> lock(mtx);
        pose = initial_pose;
        pose_graph.addNode(0, pose, true);
    }

    // ── Register visual references from pre-mapped images ───────────────

    void registerVisualReferences(const std::vector<VisualReference>& refs) {
        if (!mast3r_available) return;
        mast3r.registerTrajectory(refs, config.visual_ref_stride);
    }

    // ── Camera callback (store latest frame for visual reloc) ───────────

    void onCamera(const CameraImage& image) {
        std::lock_guard<std::mutex> lock(mtx);
        last_camera_frame = image;
    }

    // ── IMU callback ────────────────────────────────────────────────────

    void onIMU(const IMUReading& reading, float dt) {
        std::lock_guard<std::mutex> lock(mtx);
        imu_preint.integrate(reading, imu_bias, dt);
    }

    // ── LiDAR callback (main localization) ──────────────────────────────

    struct LocalizationResult {
        Iso3 pose;
        float fitness;
        float rmse;
        LocalizerState state;
        bool loop_detected;
        bool visual_reloc_used;
        std::string visual_match_id;
    };

    LocalizationResult onScan(const pcl::PointCloud<pcl::PointXYZ>& raw_scan) {
        std::lock_guard<std::mutex> lock(mtx);

        LocalizationResult result;
        result.loop_detected = false;
        result.visual_reloc_used = false;

        // 1) IMU prediction
        Iso3 predicted = pose;
        predicted.translation() +=
            pose.rotation() * imu_preint.delta_position +
            velocity * static_cast<float>(imu_preint.dt_sum);
        predicted.linear() =
            pose.rotation() * imu_preint.delta_rotation.toRotationMatrix();

        imu_preint.reset();

        // 2) Downsample scan
        pcl::PointCloud<pcl::PointXYZ>::Ptr scan(new pcl::PointCloud<pcl::PointXYZ>);
        pcl::VoxelGrid<pcl::PointXYZ> vg;
        vg.setInputCloud(pcl::PointCloud<pcl::PointXYZ>::Ptr(
            new pcl::PointCloud<pcl::PointXYZ>(raw_scan)));
        vg.setLeafSize(config.scan_voxel_size, config.scan_voxel_size, config.scan_voxel_size);
        vg.filter(*scan);

        // 3) Get local submap
        auto local_map = spatial_index.getLocalMap(predicted.translation());

        if (local_map->empty()) {
            pose = predicted;
            result.pose = pose;
            result.fitness = 0.0f;
            result.rmse = 1e6f;
            result.state = state;
            return result;
        }

        Iso3 registration_result_pose = predicted;

        if (state == LocalizerState::TRACKING) {
            // 4) NDT registration
            auto ndt_result = ndt_map.align(*scan, predicted,
                                            config.ndt_max_iterations,
                                            config.ndt_convergence);

            // 5) ICP refinement
            icp.max_correspondence_dist = config.icp_max_corr_dist;
            icp.max_iterations = config.icp_max_iterations;
            icp.convergence_thresh = config.icp_convergence;

            auto icp_result = icp.align(*scan, *local_map, ndt_result.transform);

            result.fitness = icp_result.fitness;
            result.rmse = icp_result.rmse;

            // 6) Accept or reject
            if (icp_result.fitness >= config.min_fitness &&
                icp_result.rmse <= config.max_rmse) {
                registration_result_pose = icp_result.transform;
                consecutive_failures = 0;
            } else {
                consecutive_failures++;
                if (consecutive_failures >= config.lost_frame_threshold)
                    state = LocalizerState::LOST;
                registration_result_pose = predicted;
            }
        }
        else if (state == LocalizerState::LOST || state == LocalizerState::RELOCALIZATION) {
            state = LocalizerState::RELOCALIZATION;

            // ── VISUAL RELOCALIZATION (MASt3R) ──────────────────────────
            // Try vision first: it handles symmetric/featureless spaces
            // where geometric methods fail. The retrieval model (ASMK)
            // in the MASt3R service finds the best reference image match
            // without brute-force, then dense matching + PnP gives pose.

            bool visual_success = false;
            if (config.use_mast3r && mast3r_available && !last_camera_frame.empty()) {
                auto vr = mast3r.relocalize(
                    last_camera_frame,
                    predicted.translation(),
                    config.mast3r_hint_radius
                );

                if (vr.success && vr.inlier_ratio >= config.mast3r_min_inliers) {
                    // Visual pose is a coarse estimate — refine with ICP against local map
                    auto icp_refined = icp.align(*scan, *local_map, vr.pose);

                    if (icp_refined.fitness >= config.min_fitness &&
                        icp_refined.rmse <= config.max_rmse) {
                        registration_result_pose = icp_refined.transform;
                    } else {
                        // ICP refinement failed — use raw visual pose
                        // (still better than random guesses)
                        registration_result_pose = vr.pose;
                    }

                    visual_success = true;
                    result.visual_reloc_used = true;
                    result.visual_match_id = vr.matched_reference;

                    state = LocalizerState::TRACKING;
                    consecutive_failures = 0;
                }
            }

            // ── GEOMETRIC RELOCALIZATION (fallback) ─────────────────────
            // Random pose sampling + NDT + ICP
            if (!visual_success) {
                registration_result_pose = relocalizeGeometric(*scan, *local_map, predicted);
            }
        }

        // Update pose
        velocity = (registration_result_pose.translation() - pose.translation());
        pose = registration_result_pose;
        frame_id++;

        // 7) Keyframe management
        if (frame_id % config.keyframe_interval == 0) {
            uint64_t kf_id = keyframe_counter++;

            pose_graph.addNode(kf_id, pose);
            if (kf_id > 0) {
                Iso3 relative = pose_graph.nodes[kf_id - 1].pose.inverse() * pose;
                Eigen::Matrix<float, 6, 6> info = Eigen::Matrix<float, 6, 6>::Identity();
                pose_graph.addEdge(kf_id - 1, kf_id, relative, info);
            }

            loop_detector.addKeyframe(kf_id, pose, *scan);

            // Auto-register visual reference at keyframes
            // The retrieval model in the MASt3R service indexes these
            // so future relocalization queries find the best match fast
            if (config.use_mast3r && mast3r_available &&
                !last_camera_frame.empty() &&
                kf_id % config.visual_ref_stride == 0)
            {
                VisualReference vref;
                vref.id = "kf_" + std::to_string(kf_id);
                vref.image = last_camera_frame;
                vref.pose = pose;
                vref.position = pose.translation();
                mast3r.registerReference(vref);
            }

            // Loop detection
            auto loops = loop_detector.detect();

            if (!loops.empty()) {
                result.loop_detected = true;

                for (auto& lc : loops) {
                    // Optionally verify loop closure with MASt3R visual matching
                    // if we have stored images for both keyframes
                    Iso3 T_query = pose;
                    Iso3 T_match = pose_graph.nodes[lc.match_id].pose;
                    Iso3 relative = T_match.inverse() * T_query;

                    // Loop edges get higher confidence (information) than odometry
                    Eigen::Matrix<float, 6, 6> loop_info =
                        Eigen::Matrix<float, 6, 6>::Identity() * 10.0f;

                    // If MASt3R is available, try to verify the loop visually
                    // for even higher confidence
                    if (config.use_mast3r && mast3r_available &&
                        !last_camera_frame.empty())
                    {
                        // Find reference image for the matched keyframe
                        std::string match_ref_id = "kf_" + std::to_string(lc.match_id);
                        std::lock_guard<std::mutex> rlock(mast3r.ref_mtx);
                        for (auto& ref : mast3r.references) {
                            if (ref.id == match_ref_id) {
                                auto match_result = mast3r.match(last_camera_frame, ref.image);
                                if (match_result.num_matches > 50) {
                                    // Strong visual match — boost loop confidence
                                    loop_info *= 5.0f;
                                }
                                break;
                            }
                        }
                    }

                    pose_graph.addEdge(lc.match_id, lc.query_id, relative,
                                       loop_info, PoseEdge::LOOP_CLOSURE);
                }

                // 8) Optimize pose graph
                pose_graph.optimize(5);

                if (!pose_graph.nodes.empty())
                    pose = pose_graph.nodes.back().pose;
            }
        }

        result.pose = pose;
        result.state = state;
        return result;
    }

private:
    // ── Geometric relocalization (random sampling + NDT + ICP) ──────────

    Iso3 relocalizeGeometric(const pcl::PointCloud<pcl::PointXYZ>& scan,
                             const pcl::PointCloud<pcl::PointXYZ>& local_map,
                             const Iso3& last_known)
    {
        std::mt19937 rng(42);
        std::uniform_real_distribution<float> pos_dist(-config.reloc_radius, config.reloc_radius);
        std::uniform_real_distribution<float> angle_dist(-M_PI, M_PI);

        Iso3 best = last_known;
        float best_score = 1e6f;

        for (int attempt = 0; attempt < config.reloc_attempts; ++attempt) {
            Iso3 guess = last_known;
            guess.translation() += Vec3(pos_dist(rng), pos_dist(rng), pos_dist(rng) * 0.1f);
            guess.linear() = Eigen::AngleAxisf(angle_dist(rng), Vec3::UnitZ()).toRotationMatrix()
                           * last_known.rotation();

            auto ndt_result = ndt_map.align(scan, guess,
                                            config.ndt_max_iterations,
                                            config.ndt_convergence);

            auto icp_result = icp.align(scan, local_map, ndt_result.transform);

            if (icp_result.fitness >= config.min_fitness &&
                icp_result.rmse < best_score) {
                best = icp_result.transform;
                best_score = icp_result.rmse;
            }
        }

        if (best_score < config.max_rmse) {
            state = LocalizerState::TRACKING;
            consecutive_failures = 0;
        }

        return best;
    }
};
