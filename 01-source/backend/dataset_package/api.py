"""Flask routes for dataset package preflight, import and export."""

from contextlib import contextmanager
import io
import os
from pathlib import Path
import tempfile

from flask import Blueprint, jsonify, request, send_file, send_from_directory
from . import attachments
from . import service as package_service_module

from .service import (
    DatasetPackageError,
    PACKAGE_EXTENSION,
    PACKAGE_MIMETYPE,
)
from .delivery import DeliveryPackageService


class _CleanupFileStream:
    """Binary file stream that removes its backing temp file upon close."""

    def __init__(self, path):
        self._path = Path(path)
        self._file = self._path.open("rb")
        self._closed = False

    def read(self, size=-1):
        return self._file.read(size)

    def seek(self, offset, whence=io.SEEK_SET):
        return self._file.seek(offset, whence)

    def tell(self):
        return self._file.tell()

    def readable(self):
        return True

    def seekable(self):
        return True

    def close(self):
        if self._closed:
            return
        self._closed = True
        try:
            self._file.close()
        finally:
            try:
                self._path.unlink(missing_ok=True)
            except OSError:
                pass

    def __del__(self):
        try:
            self.close()
        except Exception:
            pass


def register_dataset_package_routes(
    app,
    project_store,
    dataset_lookup=None,
    dataset_names=None,
    on_import=None,
    on_project_imported=None,
    asset_root=None,
):
    blueprint = Blueprint("dataset_package_api", __name__)
    service = DeliveryPackageService(
        project_store,
        dataset_lookup=dataset_lookup,
        dataset_names=dataset_names,
        on_import=on_import,
        on_project_imported=on_project_imported,
        asset_root=asset_root,
    )

    def error_response(exc):
        payload = {"error": exc.code, "message": str(exc)}
        if exc.details is not None:
            payload["details"] = exc.details
        return jsonify(payload), exc.status

    @contextmanager
    def staged_upload():
        upload = request.files.get("file")
        if upload is None or not upload.filename:
            raise DatasetPackageError("package_missing", "请选择 OntoTwin 数据集包")
        limit = package_service_module.MAX_PACKAGE_BYTES
        fd, raw_path = tempfile.mkstemp(prefix="ontotwin-pkg-upload-", suffix=PACKAGE_EXTENSION)
        temp_path = Path(raw_path)
        try:
            total = 0
            with os.fdopen(fd, "wb") as handle:
                while True:
                    chunk = upload.stream.read(attachments.CHUNK_SIZE)
                    if not chunk:
                        break
                    total += len(chunk)
                    if total > limit:
                        raise DatasetPackageError(
                            "package_too_large",
                            f"数据集包超过 {package_service_module.format_limit(limit)} 限制",
                            413,
                        )
                    handle.write(chunk)
            yield temp_path
        finally:
            try:
                temp_path.unlink(missing_ok=True)
            except OSError:
                pass

    @blueprint.get("/api/v2/ontology/datasets/<dataset_id>/package-summary")
    def export_summary(dataset_id):
        try:
            return jsonify(service.export_summary(dataset_id))
        except DatasetPackageError as exc:
            return error_response(exc)

    @blueprint.get("/api/v2/ontology/datasets/<dataset_id>/package")
    def export_package(dataset_id):
        fd, raw_path = tempfile.mkstemp(prefix="ontotwin-pkg-export-", suffix=PACKAGE_EXTENSION)
        os.close(fd)
        temp_path = Path(raw_path)
        stream = None
        try:
            filename, _ = service.export_package_to_file(
                dataset_id,
                temp_path,
                data_only=request.args.get('data_only') == '1',
            )
            file_size = temp_path.stat().st_size
            stream = _CleanupFileStream(temp_path)
            response = send_file(
                stream,
                mimetype=PACKAGE_MIMETYPE,
                as_attachment=True,
                download_name=filename,
                max_age=0,
            )
            response.headers["Content-Length"] = str(file_size)
            return response
        except DatasetPackageError as exc:
            if stream is not None:
                stream.close()
            else:
                try:
                    temp_path.unlink(missing_ok=True)
                except OSError:
                    pass
            return error_response(exc)
        except Exception:
            if stream is not None:
                stream.close()
            else:
                try:
                    temp_path.unlink(missing_ok=True)
                except OSError:
                    pass
            raise

    @blueprint.post("/api/v2/ontology/dataset-packages/preflight")
    def preflight():
        try:
            with staged_upload() as package_path:
                target = request.form.get('target_id')
                return jsonify(
                    service.target_preview(package_path, target) if target else service.preflight(package_path)
                )
        except DatasetPackageError as exc:
            return error_response(exc)

    @blueprint.post("/api/v2/ontology/dataset-packages/import")
    def import_package():
        try:
            with staged_upload() as package_path:
                result = service.import_delivery(
                    package_path,
                    request.form.get("target_name"),
                    target_id=request.form.get('target_id') or None,
                    expected=request.form.get('expected'),
                    stopped=request.form.get('stopped') == 'true',
                    origin=request.host_url.rstrip('/'),
                )
                return jsonify(result), 201
        except DatasetPackageError as exc:
            return error_response(exc)

    @blueprint.post('/api/v2/ontology/datasets/<dataset_id>/package-rollback')
    def rollback(dataset_id):
        try:
            return jsonify(service.rollback(dataset_id, (request.get_json(silent=True) or {}).get('stopped') is True))
        except DatasetPackageError as exc:
            return error_response(exc)

    @blueprint.post('/api/v2/ontology/datasets/<dataset_id>/package-bind')
    def bind_delivery(dataset_id):
        from ue_project_binding import bind_active_dataset, index_lookup, rebuild_index, _index_lock
        body = request.get_json(silent=True) or {}
        ue_id = str(body.get('ue_id') or '').strip()
        if dataset_id == 'demo':
            return error_response(DatasetPackageError('builtin_project', '内置项目不支持此操作', 400))
        if not ue_id or body.get('stopped') is not True:
            return error_response(DatasetPackageError('binding_confirmation_required', '请确认目标 UE 编号并停止运行', 409))
        with _index_lock:
            rebuild_index(project_store)
            previous = index_lookup(ue_id)
            for pid in {previous, dataset_id} - {None}:
                try:
                    service._require_offline(pid)
                except DatasetPackageError as exc:
                    return error_response(exc)
            if (previous or '') != str(body.get('expected_previous') or ''):
                return error_response(DatasetPackageError('binding_changed', 'UE 绑定已经变化，请刷新后重试', 409))
            ok, result = bind_active_dataset(project_store, ue_id, body.get('ue_name') or ue_id,
                                            force=body.get('replace') is True, target_project_id=dataset_id)
            if not ok:
                return jsonify(result), 409
            for pid in {previous, dataset_id} - {None}:
                project = project_store.read_project(pid)
                if project:
                    service._notify(project)
            return jsonify(result)

    @blueprint.get('/api/v2/project-assets/<project_id>/web/<path:filename>')
    def delivery_web(project_id, filename):
        if not project_store.read_project(project_id):
            return jsonify({'message': '项目不存在'}), 404
        try:
            root = attachments.project_dir(service.asset_root, project_id) / 'web'
            relative = attachments.safe_relative(filename)
            if not (root / relative).resolve().is_relative_to(root.resolve()):
                raise ValueError('资源路径越界')
            return send_from_directory(root, relative)
        except ValueError:
            return jsonify({'message': '资源路径无效'}), 400

    app.register_blueprint(blueprint)
    return service
