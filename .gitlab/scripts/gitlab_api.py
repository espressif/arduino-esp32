import json
import os
import shutil
import time
from http.client import HTTPException
from urllib.error import HTTPError, URLError
from urllib.parse import urlencode
from urllib.request import Request, urlopen


class GitLabError(RuntimeError):
    pass


class GitLabAPI:
    def __init__(self):
        self.base = os.environ["CI_API_V4_URL"].rstrip("/")
        token = os.environ.get("GITLAB_API_TOKEN") or os.environ.get("PRIVATE_TOKEN")
        self.auth = (
            ("PRIVATE-TOKEN", token)
            if token
            else ("JOB-TOKEN", os.environ["CI_JOB_TOKEN"])
        )

    def get(self, path, output=None):
        req = Request(f"{self.base}/{path}")
        # Artifact downloads may redirect to object storage. Do not forward the API token.
        req.add_unredirected_header(*self.auth)
        for attempt in range(3):
            try:
                with urlopen(req, timeout=30) as response:
                    if output is not None:
                        with output.open("wb") as file:
                            shutil.copyfileobj(response, file)
                        return None
                    return json.load(response)
            except HTTPError as exc:
                if attempt == 2 or exc.code not in {429, 500, 502, 503, 504}:
                    raise GitLabError(f"GET {path}: HTTP {exc.code}") from exc
            except (URLError, TimeoutError, HTTPException) as exc:
                if attempt == 2:
                    raise GitLabError(f"GET {path}: {exc}") from exc
            except (ValueError, OSError) as exc:
                raise GitLabError(f"GET {path}: {exc}") from exc
            time.sleep(2**attempt)

    def pages(self, path, **params):
        page = 1
        while True:
            query = urlencode(dict(params, per_page=100, page=page))
            entries = self.get(f"{path}?{query}")
            if not isinstance(entries, list) or not all(
                isinstance(entry, dict) for entry in entries
            ):
                raise GitLabError(f"GET {path}: invalid list on page {page}")
            yield from entries
            if len(entries) < 100:
                return
            page += 1
