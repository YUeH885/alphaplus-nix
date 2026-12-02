#!/usr/bin/env python3
"""Hardware validation of rear (LG AWB) and front (QTI AWB) face assist and 4-camera switching."""

import argparse

import libcamera as lc

from camera_hw_common import C, DRAFT, find_camera, run_capture


def test_rear_face_cadence(cm, cam, cam_id):
    print(f"Testing {cam_id} LG AWB face cadence, multi-face and manual AWB switching...", flush=True)
    ctrl_names = {c.name for c in cam.controls}
    for required in ("FaceDetectMode", "FaceDetectFaceRectangles", "FaceDetectFaceScores"):
        assert required in ctrl_names, f"Missing control {required} on {cam_id}"

    def request_controls(idx):
        ctrls = {
            C.AeEnable: True,
            C.AwbEnable: True,
            DRAFT.FaceDetectMode: DRAFT.FaceDetectModeEnum.Full,
        }
        if 20 <= idx < 50:
            ctrls[DRAFT.FaceDetectFaceRectangles] = [lc.Rectangle(400, 300, 800, 500)]
            ctrls[DRAFT.FaceDetectFaceScores] = [90]
        elif 50 <= idx < 70:
            ctrls[DRAFT.FaceDetectFaceRectangles] = [
                lc.Rectangle(400, 300, 800, 500),
                lc.Rectangle(100, 100, 300, 300),
            ]
            ctrls[DRAFT.FaceDetectFaceScores] = [90, 80]
        elif 70 <= idx < 90:
            ctrls[DRAFT.FaceDetectMode] = DRAFT.FaceDetectModeEnum.Off
            ctrls[DRAFT.FaceDetectFaceRectangles] = []
        elif 90 <= idx < 105:
            ctrls[C.AwbEnable] = False
            ctrls[C.ColourGains] = (1.5, 2.0)
            ctrls[DRAFT.FaceDetectMode] = DRAFT.FaceDetectModeEnum.Off
        return ctrls

    results = run_capture(cm, cam, (2016, 1136), 120, request_controls)

    for r in results[0:16]:
        assert not r["face_rects"], f"Expected no face in baseline: {r}"
        assert r["awb"] is True and r["wb"] is not None

    for r in results[20:22]:
        assert not r["face_rects"], f"Expected debounce cadence without face: {r}"

    stable = [r for r in results[28:45] if r["face_rects"]]
    assert len(stable) >= 14, f"Expected stable face detected, got {len(stable)}"
    for r in stable:
        assert len(r["face_rects"]) == 1
        rect = r["face_rects"][0]
        assert abs(rect.x - 400) <= 2 and abs(rect.y - 300) <= 2
        assert abs(rect.width - 800) <= 2 and abs(rect.height - 500) <= 2
        assert len(r["face_scores"]) == 1 and r["face_scores"][0] in (50, 100)

    multi = [r for r in results[55:66] if r["face_rects"] and len(r["face_rects"]) == 2]
    assert len(multi) >= 10, f"Expected 2 faces detected, got {len(multi)}"
    for r in multi:
        assert len(r["face_scores"]) == 2 and all(s in (50, 100) for s in r["face_scores"])

    for r in results[75:89]:
        assert not r["face_rects"], f"Expected cleared face: {r}"

    for r in results[95:105]:
        assert r["awb"] is False
        assert abs(r["wb"][0] - 1.5) < 0.05 and abs(r["wb"][1] - 2.0) < 0.05

    for r in results[110:120]:
        assert r["awb"] is True and 1500 <= r["cct"] <= 12000

    print(f"PASS: {cam_id} face cadence, multi-face and AWB switching.", flush=True)


def test_front_face_cadence(cm, cam):
    print("Testing IMX520 face cadence, FaceSizeSort and manual AWB switching...", flush=True)

    def request_controls(idx):
        ctrls = {
            C.AeEnable: True,
            C.AwbEnable: True,
            DRAFT.FaceDetectMode: DRAFT.FaceDetectModeEnum.Full,
        }
        if 20 <= idx < 50:
            ctrls[DRAFT.FaceDetectFaceRectangles] = [lc.Rectangle(400, 300, 800, 500)]
            ctrls[DRAFT.FaceDetectFaceScores] = [90]
        elif 50 <= idx < 70:
            ctrls[DRAFT.FaceDetectFaceRectangles] = [
                lc.Rectangle(100, 100, 200, 200),
                lc.Rectangle(300, 200, 1000, 600),
            ]
            ctrls[DRAFT.FaceDetectFaceScores] = [70, 95]
        elif 70 <= idx < 90:
            ctrls[DRAFT.FaceDetectFaceRectangles] = []
        elif 90 <= idx < 105:
            ctrls[C.AwbEnable] = False
            ctrls[C.ColourGains] = (1.5, 2.0)
        return ctrls

    results = run_capture(cm, cam, (1632, 924), 120, request_controls)

    for r in results[0:16]:
        assert r["face_rects"] is None and r["face_scores"] is None and r["awb"] is True

    for r in results[20:26]:
        assert r["face_rects"] is None or r["face_scores"] is None

    stable = [r for r in results[28:46] if r["face_rects"] is not None]
    assert len(stable) >= 15, f"Expected face detected in stable period, got {len(stable)}"
    for r in stable:
        assert len(r["face_rects"]) == 1
        rect = r["face_rects"][0]
        assert abs(rect.x - 400) <= 2 and abs(rect.y - 300) <= 2
        assert abs(rect.width - 800) <= 2 and abs(rect.height - 500) <= 2
        assert len(r["face_scores"]) == 1 and r["face_scores"][0] > 0

    sorted_results = [r for r in results[50:66] if r["face_rects"] is not None]
    assert len(sorted_results) >= 12, f"Expected faces detected in two-face period, got {len(sorted_results)}"
    for r in sorted_results:
        assert len(r["face_rects"]) == 1
        rect = r["face_rects"][0]
        assert abs(rect.x - 300) <= 2 and abs(rect.y - 200) <= 2
        assert abs(rect.width - 1000) <= 2 and abs(rect.height - 600) <= 2

    for r in results[70:86]:
        assert r["face_rects"] is None and r["face_scores"] is None

    for r in results[95:105]:
        assert r["awb"] is False
        assert abs(r["wb"][0] - 1.5) < 0.05 and abs(r["wb"][1] - 2.0) < 0.05

    for r in results[110:120]:
        assert r["awb"] is True and 1500 <= r["cct"] <= 12000

    print("PASS: Front camera face cadence, selection and AWB switching.", flush=True)


def test_stop_and_restart(cm, cam, size, *, check_initial_cct=None):
    def dummy(_):
        return {C.AeEnable: True, C.AwbEnable: True}

    res1 = run_capture(cm, cam, size, 10, dummy)
    assert len(res1) == 10
    if check_initial_cct is not None:
        assert res1[0]["cct"] == check_initial_cct
    res2 = run_capture(cm, cam, size, 15, dummy)
    assert len(res2) == 15
    if check_initial_cct is not None:
        assert res2[0]["cct"] == check_initial_cct


def test_four_camera_switching(cm):
    print("Testing four-camera switching sequence...", flush=True)
    for sensor in ("s5k3m5", "imx351", "imx363", "imx520"):
        cam = find_camera(cm, sensor)
        cam.acquire()
        try:
            size = (2016, 1136) if sensor != "imx520" else (1632, 924)
            res = run_capture(cm, cam, size, 10, lambda _: {C.AeEnable: True, C.AwbEnable: True})
            assert len(res) == 10 and res[-1]["wb"] is not None and res[-1]["cct"] > 0
            print(f"  Camera {sensor} OK (CCT={res[-1]['cct']}, WB={res[-1]['wb']})", flush=True)
        finally:
            cam.release()
    print("PASS: Four-camera switching verified.", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mode", choices=("all", "rear", "front"), default="all")
    args = parser.parse_args()

    cm = lc.CameraManager.singleton()
    print(f"Available cameras: {[c.id for c in cm.cameras]}")

    if args.mode in ("all", "rear"):
        for sensor in ("imx363", "imx351", "s5k3m5"):
            cam = find_camera(cm, sensor)
            cam.acquire()
            try:
                test_rear_face_cadence(cm, cam, sensor)
                test_stop_and_restart(cm, cam, (2016, 1136))
            finally:
                cam.release()

    if args.mode in ("all", "front"):
        cam = find_camera(cm, "imx520")
        cam.acquire()
        try:
            test_front_face_cadence(cm, cam)
            test_stop_and_restart(cm, cam, (1632, 924), check_initial_cct=5000)
        finally:
            cam.release()

    test_four_camera_switching(cm)
    print("All face assist and four-camera hardware tests PASSED.", flush=True)


if __name__ == "__main__":
    main()
