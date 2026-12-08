"""Compatibility import for integrations that use the old reader module."""

import sys

from .. import reader_widget

sys.modules[__name__] = reader_widget
