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


@pytest.fixture(scope="module", autouse=True)
def limit_threads():
    previous = torch.get_num_threads()
    torch.set_num_threads(2)
    yield
    torch.set_num_threads(previous)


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


def test_gain_and_master(tmp_path):
    """Train a 2-D control surface and exercise all six exported models."""
    amp = fit.Amp(fit.read_lite(SOURCE), (2, 3), (6, 4))
    grid = [[g, m] for g in (2, 5, 8) for m in (3, 7)]
    doc = {"base": str(SOURCE), "base_at": [2, 3], "controls": ["Gain", "Master"],
           "fit": [], "check": [], "export": grid}
    for seed, (gain, master) in enumerate([(2, 3), (8, 3), (2, 7), (8, 7), (5, 5)]):
        x = phrase(seed, 9600)
        # Two independent physical changes, one before saturation and one after it.
        wet = render(amp, x * np.float32(2**((gain - 2) / 6)), [2, 3])
        wet *= np.float32(1.4**((master - 3) / 4))
        row = {"at": [gain, master], "dry": f"{seed}-dry.wav", "wet": f"{seed}-wet.wav"}
        sf.write(tmp_path / row["dry"], x, 48000, subtype="FLOAT")
        sf.write(tmp_path / row["wet"], wet, 48000, subtype="FLOAT")
        doc["fit" if gain != 5 else "check"].append(row)
    path = tmp_path / "manifest.json"
    path.write_text(json.dumps(doc))
    output = tmp_path / "bank"
    score, = fit.run(path, output, 180, 0.05)["checks"]
    assert score["blend_esr"] < score["corners_only_esr"]
    for g, m in grid:
        model = fit.read_lite(output / f"Learned Gain {g} Master {m}.nam")
        assert model["version"] == amp.base["version"]
        meta = model["metadata"]["dynamic_amp"]
        assert meta["controls"] == ["Gain", "Master"] and meta["at"] == [g, m]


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


@pytest.mark.parametrize("middle", [False, True])
def test_original_endpoint_blend_wins(tmp_path, middle, capsys):
    # Gain 4 is exact with the adjacent 2/5 models. The 2/8 range misses this bend.
    path = demo(tmp_path / "demo")
    doc = json.loads(path.read_text())
    if middle:
        doc["fit"].append(doc["check"].pop())
        levels = {2: 1., 4: 1.1, 5: 1.15, 8: 1.45}
    else:
        doc["check"] = [doc["check"][1]]
        levels = {2: 1., 5: 1.25, 8: 1.5}
    doc["export"] = [[2], [8]]
    for row in doc["fit"] + doc["check"]:
        gain, = row["at"]
        model = fit.read_lite(SOURCE)
        model["weights"][-1] *= levels[gain]
        model["config"]["head_scale"] = model["weights"][-1]
        row["wet"] = f"{gain}.nam"
        (path.parent / row["wet"]).write_text(json.dumps(model))
    path.write_text(json.dumps(doc))
    with pytest.raises(ValueError, match="original NAM Blend"):
        fit.run(path, tmp_path / "bank", 60, 0.05)
    check, = json.loads(capsys.readouterr().out)["checks"]
    assert check["original_blend_esr"] < 1e-10
    assert not (tmp_path / "bank").exists()


def test_original_blend_uses_only_the_surrounding_cell():
    amp = fit.Amp(fit.read_lite(SOURCE), (2, 3), (6, 4))
    dry = torch.from_numpy(phrase(8, 9600))
    # At (4, 5) the unneeded Gain 8 row is missing. The four local weights
    # should be 1/6, 1/6, 1/3 and 1/3 for a Master midpoint of 3 and 7.
    originals = {}
    for point, level in zip([(2, 3), (2, 7), (5, 3), (5, 7)], (1., 1.2, 1.3, 1.5)):
        base = fit.read_lite(SOURCE)
        base["weights"][-1] *= level
        originals[point] = fit.Amp(base, point, (6, 4))
    wet = 1.3 * torch.from_numpy(render(amp, dry.numpy(), [2, 3]))
    exported = {(g, m): amp for g in (2, 8) for m in (3, 7)}
    args = (amp, exported, (4, 5), [[2, 8], [3, 7]], (dry, wet), ([[2, 5, 8], [3, 7]], originals))
    assert fit.errors(*args)["original_blend_esr"] < 1e-10
    del originals[(5, 7)]
    assert "original_blend_esr" not in fit.errors(*args)


def test_unmodeled_eq_is_rejected(tmp_path):
    # A separate high-pass filter changes frequency response beyond the fixed kernels.
    path = demo(tmp_path / "demo")
    doc = json.loads(path.read_text())
    doc["controls"] = ["Bass"]
    amp = fit.Amp(fit.read_lite(SOURCE), (2,), (6,))
    for row in doc["fit"] + doc["check"]:
        x, _ = sf.read(path.parent / row["dry"], dtype="float32")
        y = render(amp, x, [2])
        y[1:] -= 0.95 * (row["at"][0] - 2) / 6 * y[:-1]
        sf.write(path.parent / row["wet"], y, 48000, subtype="FLOAT")
    path.write_text(json.dumps(doc))
    with pytest.raises(ValueError, match="Holdout failed|Poor fit"):
        fit.run(path, tmp_path / "bank", 60, 0.01)
    assert not (tmp_path / "bank").exists()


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


def test_core_versions(tmp_path):
    for fixture in SOURCE.parent.glob("a2-*.nam"):
        assert fit.read_lite(fixture)["version"] == "0.7.0"
    model = fit.read_lite(SOURCE)
    path = tmp_path / "version.nam"
    for version in ("0.5.0", "0.6.1", "0.7.0"):
        path.write_text(json.dumps(dict(model, version=version)))
        assert fit.read_lite(path)["version"] == version
    with pytest.warns(UserWarning, match="partially"):
        fit.check_version({"version": "0.7.1"})
    for version in (None, 0.7, "0.7", "0.7.0-beta", "0.4.99", "0.8.0", "1.0.0", "0.6.2147483648"):
        with pytest.raises(ValueError, match="NAM version"):
            fit.check_version({"version": version})
    for level in ("outer", "lite", "full"):
        container = json.loads(SOURCE.read_text())
        if level == "outer":
            del container["version"]
        else:
            container["config"]["submodels"][int(level == "full")]["model"]["version"] = "0.8.0"
        path.write_text(json.dumps(container))
        with pytest.raises(ValueError, match="NAM version"):
            fit.read_lite(path)


def test_recheck_serialized_version_before_publishing(tmp_path, monkeypatch):
    path = demo(tmp_path / "demo")
    output = tmp_path / "bank"
    freeze = fit.Amp.freeze

    def broken_export(amp, at):
        model = freeze(amp, at)
        del model["version"]
        return model

    monkeypatch.setattr(fit.Amp, "freeze", broken_export)
    with pytest.raises(ValueError, match="NAM version"):
        fit.run(path, output, 2, 0.05)
    assert not output.exists()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    torch.set_num_threads(2)
    print(demo(parser.parse_args().folder))
