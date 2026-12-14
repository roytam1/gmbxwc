# Vendored Unicode data

Sources for `NORM.DAT` (Unicode normalization), tracked verbatim from
unicode.org:

| File | Source |
|---|---|
| `UnicodeData.txt` | `https://www.unicode.org/Public/18.0.0/ucd/UnicodeData.txt` |
| `CompositionExclusions.txt` | `https://www.unicode.org/Public/18.0.0/ucd/CompositionExclusions.txt` |
| `NormalizationTest.txt` | `https://www.unicode.org/Public/18.0.0/ucd/NormalizationTest.txt` |
| `LICENSE.txt` | `https://www.unicode.org/license.txt` |

Version: **Unicode 18.0.0**. The version is recorded in the `NORM.DAT` header
(`unicode_version`), so the C normalizer can report/reject a mismatch if a
future format ever needs it.

`NormalizationTest.txt` is not embedded in `NORM.DAT`; it is the conformance
suite used by the normalization tests. Rebuild with:

```bat
python build_cpbl_norm.py unicode\UnicodeData.txt unicode\CompositionExclusions.txt NORM.DAT
```

Do not edit these files by hand. Re-download and pin a new version together
with a `build_cpbl_norm.py` run and the conformance test.
