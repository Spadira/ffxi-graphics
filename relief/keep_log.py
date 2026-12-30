"""Before a test: a log of the real game becomes d3d9bias_play_<date>.log, so the test's own log can't overwrite it.
(The DLL asks Windows for its folder, so tests can't be sent elsewhere.) A running game's log is locked and stays put."""
import os, glob, time
def keep(root=os.path.join(os.environ['LOCALAPPDATA'], 'FFXIChain')):
    for f in glob.glob(os.path.join(root, '*', 'd3d9bias.log')):
        try:
            with open(f, encoding='latin1') as h: play = "watching FFXiMain's zone file opens" in h.read(20000)
            if play: os.rename(f, f[:-4] + time.strftime('_play_%Y%m%d_%H%M%S.log', time.localtime(os.path.getmtime(f)))); print('kept the play log of', os.path.basename(os.path.dirname(f)))
        except OSError: pass
if __name__ == '__main__': keep()
