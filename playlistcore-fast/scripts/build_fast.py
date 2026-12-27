"""Build/test this project with its bundled common Fast packager."""
from pathlib import Path
import sys
sys.dont_write_bytecode = True
from common.fast_build import main

if __name__ == "__main__":
    main(Path(__file__).resolve().parents[1])
