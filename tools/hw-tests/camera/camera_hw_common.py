"""Shared libcamera hardware capture helpers for LM-G820N camera tests."""

from __future__ import annotations

import selectors
import time

import libcamera as lc

C = lc.controls
DRAFT = lc.controls.draft


def find_camera(cm, sensor_substring: str):
    cam = next((c for c in cm.cameras if sensor_substring in c.id), None)
    if cam is None:
        raise LookupError(f"Camera matching '{sensor_substring}' not found")
    return cam


def run_capture(cm, cam, size, frames, request_fn, *, extra_timeout: float = 15.0):
    cfg = cam.generate_configuration([lc.StreamRole.Viewfinder])
    sc = cfg.at(0)
    sc.size = lc.Size(*size)
    cam.configure(cfg)
    stream = sc.stream
    allocator = lc.FrameBufferAllocator(cam)
    assert allocator.allocate(stream) > 0, "Failed to allocate buffers"

    requests = []
    for buffer in allocator.buffers(stream):
        req = cam.create_request()
        req.add_buffer(stream, buffer)
        requests.append(req)

    submitted = 0
    submitted_info = {}

    def queue_req(req):
        nonlocal submitted
        controls = request_fn(submitted)
        for key, value in controls.items():
            req.set_control(key, value)
        submitted_info[req] = (submitted, controls)
        cam.queue_request(req)
        submitted += 1

    cam.start()
    for req in requests:
        queue_req(req)

    selector = selectors.DefaultSelector()
    selector.register(cm.event_fd, selectors.EVENT_READ)
    results = []
    deadline = time.monotonic() + frames / 20.0 + extra_timeout

    try:
        while len(results) < frames:
            assert time.monotonic() < deadline, f"Capture timed out ({len(results)}/{frames} frames)"
            if not selector.select(1):
                continue
            for req in cm.get_ready_requests():
                fb = req.buffers[stream]
                assert fb.metadata.status == lc.FrameMetadata.Status.Success
                md = req.metadata
                req_idx, req_ctrls = submitted_info[req]
                results.append({
                    "req_idx": req_idx,
                    "req_ctrls": req_ctrls,
                    "seq": fb.metadata.sequence,
                    "timestamp": fb.metadata.timestamp,
                    "sensor_timestamp": md.get(C.SensorTimestamp),
                    "awb": md.get(C.AwbEnable),
                    "wb": md.get(C.ColourGains),
                    "cct": md.get(C.ColourTemperature),
                    "ccm": md.get(C.ColourCorrectionMatrix),
                    "face_mode": md.get(DRAFT.FaceDetectMode),
                    "face_rects": md.get(DRAFT.FaceDetectFaceRectangles),
                    "face_scores": md.get(DRAFT.FaceDetectFaceScores),
                })
                if len(results) < frames:
                    req.reuse()
                    queue_req(req)
        results.sort(key=lambda r: r["req_idx"])
        return results[:frames]
    finally:
        cam.stop()
        cm.get_ready_requests()
        selector.close()
