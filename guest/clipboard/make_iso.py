"""Create a read-only Windows helper CD using pycdlib."""
from pathlib import Path
import argparse
import pycdlib

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('executable', type=Path)
parser.add_argument('output', type=Path)
args = parser.parse_args()
iso = pycdlib.PyCdlib()
iso.new(interchange_level=3, vol_ident='EVQTOOLS', joliet=3)
iso.add_file(str(args.executable), iso_path='/CLIPBOARD.EXE;1', joliet_path='/Clipboard.exe')
iso.write(str(args.output))
iso.close()
