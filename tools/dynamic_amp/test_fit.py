"""CPU exercises for fit.py, including a dial sweep on a synthetic input."""

import argparse
import json
from pathlib import Path

import numpy as np
import pytest
import soundfile as sf
import torch

import fit

SOURCE = Path(__file__).resolve().parents[2] / "test/files/a2-amp-test.nam"


def phrase(seed, n=24000):
    """Produce a new short DI-like sequence of harmonic bursts per take."""
    rng = np.random.default_rng(seed)
    t = np.arange(n) / 48000
    freq = rng.choice([82, 98, 110, 147, 196], n // 4800).repeat(4800)
    phase = np.cumsum(freq / 48000 * 2 * np.pi)
    x = sum(np.sin(h * phase) / h for h in range(1, 21))
    x += rng.normal(0, 0.1, n)
    return (0.05 * x * np.exp(-15 * (t % 0.1))).astype(np.float32)


@torch.no_grad()
def render(amp, dry, position):
    signal = torch.nn.functional.pad(torch.from_numpy(dry), (fit.HISTORY, 0))
    return amp(signal, position).numpy()


def demo(folder):
    """Create independently played DI and reference pairs. Keep the centre for validation."""
    folder.mkdir()
    amp = fit.Amp(fit.read_lite(SOURCE), (2,), (6,))
    doc = {"base": str(SOURCE), "base_at": [2], "controls": ["Gain"],
           "fit": [], "check": [], "export": [[2], [5], [8]]}
    for dial in (2, 8, 4, 5):
        x = phrase(dial)
        # Nonlinear teacher: vary preamp drive, with modest compensation at the output.
        delta = (dial - 2) / 6
        y = render(amp, x * np.float32(2**delta), [2]) * np.float32(0.85**delta)
        row = {"at": [dial], "dry": f"{dial}-di.wav", "wet": f"{dial}-wet.wav"}
        sf.write(folder / row["dry"], x, 48000, subtype="FLOAT")
        sf.write(folder / row["wet"], y, 48000, subtype="FLOAT")
        doc["fit" if dial in (2, 8) else "check"].append(row)
    path = folder / "sweep.json"
    path.write_text(json.dumps(doc, indent=2), encoding="utf-8")
    return path


def test_frozen_model_preserves_response_and_anchor():
    source = fit.read_lite(SOURCE)
    amp = fit.Amp(source, (2, 3), (6, 5))
    with torch.no_grad():
        amp.coeffs.copy_(0.1 * torch.randn(amp.coeffs.shape, generator=torch.Generator().manual_seed(7)))
    assert amp.freeze([2, 3])["weights"] == amp.w.tolist()
    x = phrase(7)
    point = [4.5, 6]
    expected = render(amp, x, point)
    frozen = fit.Amp(amp.freeze(point), point, [6, 5])
    np.testing.assert_array_equal(render(frozen, x, point), expected)


def test_fit(tmp_path):
    path = demo(tmp_path / "demo")
    output = tmp_path / "bank"
    report = fit.run(path, output, 100, 0.05)
    assert all(c["blend_esr"] < 0.5 * c["reference_esr"] for c in report["checks"])
    assert all(c["blend_esr"] < 0.5 * c["corners_only_esr"] for c in report["checks"])
    assert sorted(p.stem for p in output.glob("*.nam")) == ["Learned Gain 2", "Learned Gain 5", "Learned Gain 8"]
    assert fit.read_lite(output / "Learned Gain 5.nam")["metadata"]["dynamic_amp"]["estimated"]
    assert not fit.read_lite(output / "Learned Gain 2.nam")["metadata"]["dynamic_amp"]["estimated"]
    assert fit.read_lite(output / "Learned Gain 8.nam")["weights"] != fit.read_lite(SOURCE)["weights"]
    with pytest.raises(ValueError, match="new output"):
        fit.run(path, output, 100, 0.05)


def test_holdout_and_range(tmp_path):
    path = demo(tmp_path / "demo")
    output = tmp_path / "bank"
    doc = json.loads(path.read_text())
    for bad in ([2], [9]):
        doc["check"][0]["at"] = bad
        path.write_text(json.dumps(doc))
        with pytest.raises(ValueError, match="untrained"):
            fit.run(path, output, 10, 0.05)
    doc["check"][0]["at"] = [4]
    doc["check"][0]["wet"] = "2-wet.wav"
    path.write_text(json.dumps(doc))
    with pytest.raises(ValueError, match="own wet"):
        fit.run(path, output, 10, 0.05)
    doc["check"][0]["wet"] = "4-di.wav"
    path.write_text(json.dumps(doc))
    with pytest.raises(ValueError, match="Holdout failed"):
        fit.run(path, output, 10, 0.05)
    assert not output.exists()


def test_linked_or_incomplete_grid():
    with pytest.raises(ValueError, match="independently"):
        fit.axes([(2, 2), (7, 7)])
    assert dict(fit.blend_weights([[0, 2], [0, 10]], (1, 5))) == {
        (0, 0): 0.25, (0, 10): 0.25, (2, 0): 0.25, (2, 10): 0.25
    }


def test_direct_model_and_alignment_checks(tmp_path):
    base = fit.read_lite(SOURCE)
    amp = fit.Amp(base, [3], [6])
    samples = phrase(2)
    sf.write(tmp_path / "di.wav", samples, 48000, subtype="FLOAT")
    item = {"dry": "di.wav", "wet": str(SOURCE)}
    _, wet = fit.take(tmp_path, item, amp)
    np.testing.assert_array_equal(wet, render(amp, samples, [3]))
    base["metadata"]["input_level_dbu"] = 12.
    with pytest.raises(ValueError, match="calibration"):
        fit.take(tmp_path, item, amp)
    item["wet"] = "wet.wav"
    sf.write(tmp_path / "wet.wav", samples, 44100)
    with pytest.raises(ValueError, match="48 kHz"):
        fit.take(tmp_path, item, amp)
    sf.write(tmp_path / "wet.wav", samples[1:], 48000)
    with pytest.raises(ValueError, match="alignment"):
        fit.take(tmp_path, item, amp)


def test_conditioned_or_non_lite_source_refused(tmp_path):
    model = fit.read_lite(SOURCE)
    for key, value in [("condition_dsp", {}), ("head", {})]:
        invalid = dict(model, config=dict(model["config"], **{key: value}))
        path = tmp_path / "invalid.nam"
        path.write_text(json.dumps(invalid))
        with pytest.raises(ValueError, match="A2 Lite"):
            fit.read_lite(path)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    torch.set_num_threads(2)
    print(demo(parser.parse_args().folder))
