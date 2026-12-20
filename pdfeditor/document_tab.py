"""Assemble document-only dependencies after the first open request."""

from .legacy_app import _DocumentTabBase
from .annotation_ui import AnnotationPersistenceMixin
from .annots import AnnotMixin
from .editing import EditMixin
from .editor_workspace import EditorWorkspaceMixin
from .document_tools import DocumentToolsMixin
from .pages import PagesMixin
from .printing import PrintMixin
from .textsel import TextSelectMixin
from .viewer import ViewerMixin


# MRO 주의: TextSelectMixin이 ViewerMixin보다 앞이어야 show_page 훅
# (페이지 전환 시 선택 초기화/검색 오버레이 재적용)이 동작한다.
class DocumentTab(_DocumentTabBase, EditorWorkspaceMixin, AnnotationPersistenceMixin, DocumentToolsMixin, EditMixin, PagesMixin, AnnotMixin,
                  PrintMixin, TextSelectMixin, ViewerMixin):

    """PDF tab shared by standalone and embedded workspaces."""
