#pragma once

#include <QJsonObject>

namespace leaflet::editor {

// Ensures mupdfcpp64.dll is loaded from the app directory or known fallback paths
// before any delay-loaded mupdf::ll_* call runs.
bool ensureMuPdfDllLoaded(QString* errorOut = nullptr);

// Executes a single JSON request matching pdfeditor/native_editor_worker.py.
// Throws std::runtime_error (with UTF-8 message) on validation or MuPDF errors.
QJsonObject executeRequest(const QJsonObject& request);

} // namespace leaflet::editor
