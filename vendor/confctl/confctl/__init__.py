"""confctl: read, set and remove settings in application config files.

The engine is generic; every application (--nginx, --ssh, ...) is a plugin
in plugins/<name>/.  Plugins use the names in confctl.api."""
__version__ = "0.2.0"

# core first: calc and conditions refer back to it, so whichever module is
# imported first, the engine is loaded in one order
import importlib  # noqa: E402

importlib.import_module(".core", __name__)
