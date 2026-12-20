# SPDX-License-Identifier: AGPL-3.0-only
"""SPARC DSP offline low-band MIMO generator.

This independent NumPy implementation uses ADMM and residual balancing
(https://web.stanford.edu/~boyd/admm/ and https://osqp.org/docs/solver/).
SECS2 (Kim-O-O/Sound-Equalization-and-Correction-System-2, 594f49e9)
informed timing preservation, late-energy evaluation and export checks.
Neither OSQP nor SECS2 code is included or used at runtime.
"""
