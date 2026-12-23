# ---------------------------------------------------------------

from esp_docs.conf_docs import *  # noqa: F403,F401

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

# Used for substituting variables in the documentation
rst_prolog = """
.. |version| replace:: 4.0.0
.. |idf_version| replace:: 5.5
.. |no| replace:: ❌
.. |yes| replace:: ✅
.. |n/a| replace:: ➖
"""

languages = ["en"]

# idf_targets = [
#     "esp32",
#     "esp32s2",
#     "esp32s3",
#     "esp32c3",
#     "esp32c6",
#     "esp32h2",
# ]

# link roles config
github_repo = "espressif/arduino-esp32"

# context used by sphinx_idf_theme
html_context["github_user"] = "espressif"  # noqa: F405
html_context["github_repo"] = "arduino-esp32"  # noqa: F405

html_static_path = ["../_static"]

html_js_files = ["../_static/chatbot_widget_en.js"]
html_css_files = [
    "../_static/chatbot_widget.css",
    "../_static/custom.css",
]

# Conditional content

extensions += [  # noqa: F405
    # generate_api_docs must run before dummy_build_system emits
    # 'defines-generated', which triggers run_doxygen.
    "generate_api_docs",
    "esp_docs.esp_extensions.dummy_build_system",
    "esp_docs.esp_extensions.run_doxygen",
    "sphinx_copybutton",
    "sphinx_tabs.tabs",
    "sphinx_substitution_extensions",  # For allowing substitutions inside code blocks
]

# ESP32_DOCS = [
#     "index.rst",
# ]

# ESP32S2_DOCS = ESP32_DOCS
# ESP32C3_DOCS = ESP32S2_DOCS
# ESP32S3_DOCS = ESP32S2_DOCS
# ESP32C6_DOCS = ESP32S2_DOCS
# ESP32H2_DOCS = ESP32S2_DOCS

# conditional_include_dict = {
#     "esp32": ESP32_DOCS,
#     "esp32s2": ESP32S2_DOCS,
#     "esp32c3": ESP32C3_DOCS,
#     "esp32s3": ESP32S3_DOCS,
#     "esp32c6": ESP32C6_DOCS,
#     "esp32h2": ESP32H2_DOCS,
# }

# Extra options required by sphinx_idf_theme
project_slug = "arduino-esp32"

html_theme_options = {
    "navigation_depth": -1,
}

# versions_url = "./../_static/arduino_versions.js"
