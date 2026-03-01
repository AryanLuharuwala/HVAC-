"""
MASt3R relocalization microservice.

Wraps the MASt3R vision foundation model as a FastAPI server.
The C++ localizer calls this over HTTP when GPS-denied relocalization
is needed (state == LOST).

Endpoints:
    POST /match          — match two images, return 2D-2D correspondences + 3D pointmaps
    POST /relocalize     — match query against reference DB, return best pose
    POST /register       — add reference image + pose to the map database
    DELETE /references   — clear the reference database
    GET  /health         — readiness check

Requires:
    pip install torch torchvision fastapi uvicorn pillow numpy
    # MASt3R must be installed / on PYTHONPATH:
    git clone https://github.com/naver/mast3r
    cd mast3r && pip install -e .

Run:
    python mast3r_service.py                        # default :8090
    python mast3r_service.py --port 8090 --device cuda
"""

import argparse
import base64
import io
import time
import logging
from typing import Optional
from dataclasses import dataclass, field

import numpy as np
import torch
from PIL import Image
from fastapi import FastAPI, HTTPException
from fastapi.responses import JSONResponse
from pydantic import BaseModel
import uvicorn

# ── MASt3R imports ───────────────────────────────────────────────────────────

try:
    from mast3r.model import AsymmetricMASt3R
    from mast3r.fast_nn import fast_reciprocal_NNs
    from dust3r.inference import inference
    from dust3r.utils.image import load_images
    MAST3R_AVAILABLE = True
except ImportError:
    MAST3R_AVAILABLE = False
    logging.warning("MASt3R not installed. Service will run in stub mode.")

# ── Configuration ────────────────────────────────────────────────────────────

MODEL_NAME = "MASt3R_ViTLarge_BaseDecoder_512_catmlpdpt_metric"
IMAGE_SIZE = 512
MATCH_SUBSAMPLE = 8       # descriptor subsampling for fast_reciprocal_NNs
MATCH_DIST = "dot"        # distance metric for descriptor matching
TOP_K_REFERENCES = 5      # max reference images to try during relocalization

logging.basicConfig(level=logging.INFO, format="%(asctime)s [%(levelname)s] %(message)s")
logger = logging.getLogger("mast3r_service")

# ── App ──────────────────────────────────────────────────────────────────────

app = FastAPI(title="MASt3R Relocalization Service", version="1.0")

# ── Global state ─────────────────────────────────────────────────────────────

model = None
device = "cuda"

@dataclass
class ReferenceImage:
    """A reference image from the known map with its associated pose."""
    image_id: str
    image_data: np.ndarray          # HxWx3 uint8
    pose: np.ndarray                # 4x4 float64 (world-from-camera)
    position: np.ndarray            # 3-vector (translation only, for spatial lookup)
    descriptors: Optional[np.ndarray] = None  # cached dense descriptors
    pointmap: Optional[np.ndarray] = None     # cached 3D pointmap (HxWx3)

reference_db: list[ReferenceImage] = []

# ── Pydantic models ──────────────────────────────────────────────────────────

class ImagePayload(BaseModel):
    """Base64-encoded image."""
    data: str            # base64-encoded PNG/JPEG
    width: int = 0       # optional, for validation
    height: int = 0

class MatchRequest(BaseModel):
    image1: ImagePayload
    image2: ImagePayload

class RegisterRequest(BaseModel):
    image_id: str
    image: ImagePayload
    pose: list[float]    # 16 floats, row-major 4x4

class RelocalizeRequest(BaseModel):
    query_image: ImagePayload
    max_candidates: int = TOP_K_REFERENCES
    # Optional: hint position for spatial filtering
    hint_x: Optional[float] = None
    hint_y: Optional[float] = None
    hint_z: Optional[float] = None
    hint_radius: float = 50.0      # meters

# ── Helpers ──────────────────────────────────────────────────────────────────

def decode_image(payload: ImagePayload) -> np.ndarray:
    """Decode base64 image to numpy HxWx3."""
    raw = base64.b64decode(payload.data)
    img = Image.open(io.BytesIO(raw)).convert("RGB")
    return np.array(img)

def numpy_to_pil(arr: np.ndarray) -> Image.Image:
    return Image.fromarray(arr.astype(np.uint8))

def save_temp_image(arr: np.ndarray, path: str):
    numpy_to_pil(arr).save(path)

def pose_matrix(flat: list[float]) -> np.ndarray:
    return np.array(flat, dtype=np.float64).reshape(4, 4)

def run_mast3r_pair(img1: np.ndarray, img2: np.ndarray):
    """
    Run MASt3R inference on an image pair.

    Returns:
        matches_2d_1: Nx2 array of keypoint coords in image1
        matches_2d_2: Nx2 array of keypoint coords in image2
        pointmap1: HxWx3 3D pointmap for image1
        pointmap2: HxWx3 3D pointmap for image2
        desc1: dense descriptors for image1
        desc2: dense descriptors for image2
    """
    if not MAST3R_AVAILABLE:
        # Stub: return random matches for testing
        n = 50
        h1, w1 = img1.shape[:2]
        h2, w2 = img2.shape[:2]
        return (
            np.random.rand(n, 2).astype(np.float32) * [w1, h1],
            np.random.rand(n, 2).astype(np.float32) * [w2, h2],
            np.random.randn(h1 // 4, w1 // 4, 3).astype(np.float32),
            np.random.randn(h2 // 4, w2 // 4, 3).astype(np.float32),
            None, None
        )

    # Save to temp files (MASt3R load_images expects paths)
    import tempfile, os
    with tempfile.TemporaryDirectory() as tmp:
        p1 = os.path.join(tmp, "img1.png")
        p2 = os.path.join(tmp, "img2.png")
        save_temp_image(img1, p1)
        save_temp_image(img2, p2)

        images = load_images([p1, p2], size=IMAGE_SIZE)

    with torch.no_grad():
        output = inference([tuple(images)], model, device, batch_size=1)

    # Extract predictions
    view1, pred1 = output["view1"], output["pred1"]
    view2, pred2 = output["view2"], output["pred2"]

    # Dense descriptors
    desc1 = pred1["desc"].squeeze(0)  # HxWxD
    desc2 = pred2["desc"].squeeze(0)

    # 2D-2D matches via fast reciprocal NN
    matches_im0, matches_im1 = fast_reciprocal_NNs(
        desc1, desc2,
        subsample_or_initxy1=MATCH_SUBSAMPLE,
        device=device,
        dist=MATCH_DIST
    )

    # Pointmaps (if available in pred)
    ptmap1 = pred1.get("pts3d", pred1.get("pts3d_in_other_view", None))
    ptmap2 = pred2.get("pts3d", pred2.get("pts3d_in_other_view", None))

    if ptmap1 is not None:
        ptmap1 = ptmap1.squeeze(0).cpu().numpy()
    if ptmap2 is not None:
        ptmap2 = ptmap2.squeeze(0).cpu().numpy()

    return (
        matches_im0.cpu().numpy() if torch.is_tensor(matches_im0) else np.array(matches_im0),
        matches_im1.cpu().numpy() if torch.is_tensor(matches_im1) else np.array(matches_im1),
        ptmap1,
        ptmap2,
        desc1.cpu().numpy() if torch.is_tensor(desc1) else desc1,
        desc2.cpu().numpy() if torch.is_tensor(desc2) else desc2,
    )


def estimate_pose_from_correspondences(
    pts3d_ref: np.ndarray,   # Nx3 reference 3D points (in world frame)
    pts2d_query: np.ndarray, # Nx2 query 2D keypoints
    intrinsics: np.ndarray,  # 3x3 camera matrix
) -> tuple[np.ndarray, float]:
    """
    PnP pose estimation from 3D-2D correspondences.
    Returns (4x4 pose matrix, inlier ratio).

    Falls back to Procrustes if 3D-3D correspondences are available.
    """
    try:
        import cv2

        # Need at least 6 points for solvePnP
        if len(pts3d_ref) < 6:
            return np.eye(4), 0.0

        success, rvec, tvec, inliers = cv2.solvePnPRansac(
            pts3d_ref.astype(np.float64),
            pts2d_query.astype(np.float64),
            intrinsics.astype(np.float64),
            None,
            iterationsCount=1000,
            reprojectionError=5.0,
            flags=cv2.SOLVEPNP_EPNP
        )

        if not success or inliers is None:
            return np.eye(4), 0.0

        R, _ = cv2.Rodrigues(rvec)
        T = np.eye(4)
        T[:3, :3] = R
        T[:3, 3] = tvec.flatten()

        # T is camera-from-world, invert to get world-from-camera
        T_inv = np.eye(4)
        T_inv[:3, :3] = R.T
        T_inv[:3, 3] = -R.T @ tvec.flatten()

        inlier_ratio = len(inliers) / len(pts3d_ref)
        return T_inv, inlier_ratio

    except ImportError:
        logger.warning("OpenCV not available, pose estimation disabled")
        return np.eye(4), 0.0


def procrustes_3d_3d(
    src: np.ndarray,   # Nx3 source 3D points
    tgt: np.ndarray,   # Nx3 target 3D points
) -> tuple[np.ndarray, float]:
    """
    Rigid alignment (Procrustes) of two 3D point sets.
    Returns (4x4 transform src→tgt, RMSE).
    """
    assert src.shape == tgt.shape
    n = src.shape[0]
    if n < 3:
        return np.eye(4), 1e6

    centroid_src = src.mean(axis=0)
    centroid_tgt = tgt.mean(axis=0)
    src_c = src - centroid_src
    tgt_c = tgt - centroid_tgt

    H = src_c.T @ tgt_c
    U, S, Vt = np.linalg.svd(H)
    R = Vt.T @ U.T

    # Ensure proper rotation
    if np.linalg.det(R) < 0:
        Vt[-1, :] *= -1
        R = Vt.T @ U.T

    t = centroid_tgt - R @ centroid_src

    T = np.eye(4)
    T[:3, :3] = R
    T[:3, 3] = t

    # RMSE
    transformed = (R @ src.T).T + t
    rmse = np.sqrt(np.mean(np.sum((transformed - tgt) ** 2, axis=1)))

    return T, rmse

# ── Endpoints ────────────────────────────────────────────────────────────────

@app.get("/health")
def health():
    return {
        "status": "ok",
        "mast3r_available": MAST3R_AVAILABLE,
        "model_loaded": model is not None,
        "device": device,
        "reference_count": len(reference_db),
    }


@app.post("/match")
def match_images(req: MatchRequest):
    """Match two images and return 2D correspondences + 3D pointmaps."""
    t0 = time.time()

    img1 = decode_image(req.image1)
    img2 = decode_image(req.image2)

    matches_1, matches_2, ptmap1, ptmap2, _, _ = run_mast3r_pair(img1, img2)

    elapsed = time.time() - t0
    logger.info(f"/match: {len(matches_1)} correspondences in {elapsed:.2f}s")

    result = {
        "num_matches": len(matches_1),
        "matches_image1": matches_1.tolist(),
        "matches_image2": matches_2.tolist(),
        "elapsed_ms": int(elapsed * 1000),
    }

    if ptmap1 is not None:
        result["pointmap1_shape"] = list(ptmap1.shape)
        # Encode pointmap as base64 float32 for efficiency
        result["pointmap1_b64"] = base64.b64encode(ptmap1.astype(np.float32).tobytes()).decode()
    if ptmap2 is not None:
        result["pointmap2_shape"] = list(ptmap2.shape)
        result["pointmap2_b64"] = base64.b64encode(ptmap2.astype(np.float32).tobytes()).decode()

    return JSONResponse(result)


@app.post("/register")
def register_reference(req: RegisterRequest):
    """Add a reference image with known pose to the database."""
    img = decode_image(req.image)
    pose = pose_matrix(req.pose)
    position = pose[:3, 3].copy()

    ref = ReferenceImage(
        image_id=req.image_id,
        image_data=img,
        pose=pose,
        position=position,
    )

    # Pre-compute descriptors if model is loaded
    if MAST3R_AVAILABLE and model is not None:
        import tempfile, os
        with tempfile.TemporaryDirectory() as tmp:
            p = os.path.join(tmp, "ref.png")
            save_temp_image(img, p)
            images = load_images([p, p], size=IMAGE_SIZE)  # self-pair for descriptor extraction

        with torch.no_grad():
            output = inference([tuple(images)], model, device, batch_size=1)

        ref.descriptors = output["pred1"]["desc"].squeeze(0).cpu().numpy()
        ptmap = output["pred1"].get("pts3d", None)
        if ptmap is not None:
            ref.pointmap = ptmap.squeeze(0).cpu().numpy()

    # Replace if same ID exists
    reference_db[:] = [r for r in reference_db if r.image_id != req.image_id]
    reference_db.append(ref)

    logger.info(f"/register: added reference '{req.image_id}', db size={len(reference_db)}")
    return {"status": "registered", "image_id": req.image_id, "db_size": len(reference_db)}


@app.delete("/references")
def clear_references():
    """Clear the reference image database."""
    count = len(reference_db)
    reference_db.clear()
    logger.info(f"/references: cleared {count} references")
    return {"status": "cleared", "removed": count}


@app.post("/relocalize")
def relocalize(req: RelocalizeRequest):
    """
    Match query image against reference database.
    Returns the best pose estimate.

    Pipeline:
      1. Spatially filter references (if hint position given)
      2. Run MASt3R matching: query vs each reference
      3. For each match: extract 3D-2D correspondences from pointmaps
      4. PnP + RANSAC to estimate pose
      5. Return best pose (highest inlier ratio)
    """
    t0 = time.time()

    query_img = decode_image(req.query_image)

    if not reference_db:
        raise HTTPException(status_code=400, detail="No reference images registered")

    # 1) Spatial filter
    candidates = reference_db
    if req.hint_x is not None:
        hint = np.array([req.hint_x, req.hint_y or 0, req.hint_z or 0])
        candidates = [
            r for r in reference_db
            if np.linalg.norm(r.position - hint) < req.hint_radius
        ]
        if not candidates:
            candidates = reference_db  # fallback to all

    # Sort by distance to hint (nearest first)
    if req.hint_x is not None:
        hint = np.array([req.hint_x, req.hint_y or 0, req.hint_z or 0])
        candidates = sorted(candidates, key=lambda r: np.linalg.norm(r.position - hint))

    candidates = candidates[:req.max_candidates]

    # 2-4) Match query against each candidate
    best_pose = None
    best_inlier_ratio = 0.0
    best_match_id = None
    best_num_matches = 0
    results = []

    # Default intrinsics (can be overridden per-request in future)
    h, w = query_img.shape[:2]
    fx = fy = max(h, w)  # rough estimate
    cx, cy = w / 2, h / 2
    K = np.array([[fx, 0, cx], [0, fy, cy], [0, 0, 1]], dtype=np.float64)

    for ref in candidates:
        matches_q, matches_r, ptmap_q, ptmap_r, _, _ = run_mast3r_pair(query_img, ref.image_data)

        num_matches = len(matches_q)
        if num_matches < 10:
            results.append({"ref_id": ref.image_id, "matches": num_matches, "status": "too_few"})
            continue

        # If we have a pointmap for the reference, use 3D-2D PnP
        ref_ptmap = ptmap_r if ptmap_r is not None else ref.pointmap

        if ref_ptmap is not None:
            # Get 3D points at match locations in the reference pointmap
            ph, pw = ref_ptmap.shape[:2]
            match_coords_r = matches_r.astype(int)

            # Scale match coordinates to pointmap resolution
            img_h, img_w = ref.image_data.shape[:2]
            scale_x = pw / img_w
            scale_y = ph / img_h

            valid_3d = []
            valid_2d = []
            for i in range(len(matches_r)):
                rx = int(match_coords_r[i, 0] * scale_x)
                ry = int(match_coords_r[i, 1] * scale_y)
                if 0 <= rx < pw and 0 <= ry < ph:
                    pt3d = ref_ptmap[ry, rx]
                    if np.isfinite(pt3d).all() and np.linalg.norm(pt3d) > 0.01:
                        # Transform 3D point from reference camera to world frame
                        pt_world = ref.pose[:3, :3] @ pt3d + ref.pose[:3, 3]
                        valid_3d.append(pt_world)
                        valid_2d.append(matches_q[i])

            if len(valid_3d) >= 6:
                pts3d = np.array(valid_3d, dtype=np.float64)
                pts2d = np.array(valid_2d, dtype=np.float64)
                pose_est, inlier_ratio = estimate_pose_from_correspondences(pts3d, pts2d, K)

                results.append({
                    "ref_id": ref.image_id,
                    "matches": num_matches,
                    "valid_3d2d": len(valid_3d),
                    "inlier_ratio": round(inlier_ratio, 4),
                    "status": "pnp"
                })

                if inlier_ratio > best_inlier_ratio:
                    best_inlier_ratio = inlier_ratio
                    best_pose = pose_est
                    best_match_id = ref.image_id
                    best_num_matches = num_matches
                continue

        # Fallback: if both pointmaps exist, use 3D-3D Procrustes
        if ptmap_q is not None and ref_ptmap is not None:
            ph_q, pw_q = ptmap_q.shape[:2]
            ph_r, pw_r = ref_ptmap.shape[:2]

            img_h_q, img_w_q = query_img.shape[:2]
            img_h_r, img_w_r = ref.image_data.shape[:2]

            pts_q, pts_r = [], []
            for i in range(len(matches_q)):
                qx = int(matches_q[i, 0] * pw_q / img_w_q)
                qy = int(matches_q[i, 1] * ph_q / img_h_q)
                rx = int(matches_r[i, 0] * pw_r / img_w_r)
                ry = int(matches_r[i, 1] * ph_r / img_h_r)

                if 0 <= qx < pw_q and 0 <= qy < ph_q and 0 <= rx < pw_r and 0 <= ry < ph_r:
                    pq = ptmap_q[qy, qx]
                    pr = ref_ptmap[ry, rx]
                    if np.isfinite(pq).all() and np.isfinite(pr).all():
                        pts_q.append(pq)
                        # Transform ref point to world
                        pts_r.append(ref.pose[:3, :3] @ pr + ref.pose[:3, 3])

            if len(pts_q) >= 10:
                T, rmse = procrustes_3d_3d(np.array(pts_q), np.array(pts_r))
                # The recovered T maps query-camera 3D to world, so pose = T
                inlier_ratio = max(0, 1.0 - rmse / 2.0)  # rough quality metric

                results.append({
                    "ref_id": ref.image_id,
                    "matches": num_matches,
                    "valid_3d3d": len(pts_q),
                    "rmse": round(rmse, 4),
                    "inlier_ratio": round(inlier_ratio, 4),
                    "status": "procrustes"
                })

                if inlier_ratio > best_inlier_ratio:
                    best_inlier_ratio = inlier_ratio
                    best_pose = T
                    best_match_id = ref.image_id
                    best_num_matches = num_matches
                continue

        results.append({"ref_id": ref.image_id, "matches": num_matches, "status": "no_3d_data"})

    elapsed = time.time() - t0

    response = {
        "success": best_pose is not None and best_inlier_ratio > 0.2,
        "elapsed_ms": int(elapsed * 1000),
        "candidates_tried": len(candidates),
        "results": results,
    }

    if best_pose is not None:
        response["pose"] = best_pose.flatten().tolist()  # 16 floats, row-major 4x4
        response["position"] = best_pose[:3, 3].tolist()
        response["inlier_ratio"] = round(best_inlier_ratio, 4)
        response["matched_reference"] = best_match_id
        response["num_matches"] = best_num_matches
        logger.info(
            f"/relocalize: success, ref={best_match_id}, "
            f"inliers={best_inlier_ratio:.2f}, {elapsed:.2f}s"
        )
    else:
        logger.warning(f"/relocalize: failed after {len(candidates)} candidates, {elapsed:.2f}s")

    return JSONResponse(response)


# ── Main ─────────────────────────────────────────────────────────────────────

def main():
    global model, device

    parser = argparse.ArgumentParser(description="MASt3R Relocalization Service")
    parser.add_argument("--port", type=int, default=8090)
    parser.add_argument("--host", type=str, default="0.0.0.0")
    parser.add_argument("--device", type=str, default="cuda")
    parser.add_argument("--model", type=str, default=MODEL_NAME)
    args = parser.parse_args()

    device = args.device

    if MAST3R_AVAILABLE:
        logger.info(f"Loading MASt3R model: {args.model} on {device}")
        model = AsymmetricMASt3R.from_pretrained(args.model).to(device)
        model.eval()
        logger.info("Model loaded.")
    else:
        logger.warning("MASt3R not available. Running in stub mode (random matches).")

    uvicorn.run(app, host=args.host, port=args.port)


if __name__ == "__main__":
    main()
