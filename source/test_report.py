"""Run with the path to test_diagnostics.exe; no game or audio device required."""
import csv
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from audio_report import write_report

with tempfile.TemporaryDirectory() as folder:
    path = Path(folder) / 'synthetic.jsonl'
    path.write_bytes(subprocess.check_output([sys.argv[1]]))
    assert json.loads(path.read_text().splitlines()[-1])['status']['diagnostic_drops'] == 2
    report = write_report(path)
    assert '__DATA__' not in report.read_text(encoding='utf-8')
    with path.with_suffix('.csv').open(newline='') as f:
        rows = list(csv.DictReader(f))
    assert len(rows) == 68
    startup, signal, gap, silence, left, right = rows[:6]
    assert startup['startup_frames'] == '12000' and startup['missing_frames'] == '0'
    assert signal['FL_rms_dbfs'] == '-12.0' and signal['TFL_FL'] == '1.0'
    assert signal['TFR_FL'] == '-1.0' and signal['TFL_FR'] == '0.0'
    assert signal['TBR_FL'] == '' and signal['max_queue_ms'] == '20.0'
    assert gap['missing_frames'] == '240' and gap['overflow_frames'] == '12'
    assert gap['FL_rms_dbfs'] == signal['FL_rms_dbfs']
    assert silence['nonfinite_samples'] == '1' and silence['missing_frames'] == '0'
    assert left['missing_frames'] == '480' and right['missing_frames'] == '320'
    assert left['short_blocks'] == '1' and right['short_blocks'] == '0'
    print('PASS: 12 channels, signed correlations, silence, gap boundaries, queue, overflow and telemetry saturation')
