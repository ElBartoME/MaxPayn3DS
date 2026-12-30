"""Convert the actor skins named by the campaign into native skeletal meshes."""
import argparse
import gzip
import json
import mmap
from pathlib import Path, PurePosixPath
import re
from dade.maxpayne import ras
from native_texture import texture
from pack_player import item_placement,pack_player
from kf2_model import TOPOLOGY_VERSION
from xbox_disc import archive_root


def worn_items(config,read):
    """List what a skin always wears: folder, model, bone and place on it."""
    config=re.sub(r'/\*.*?\*/|//[^\n]*','',config,flags=re.S)
    items=[]
    for block in re.findall(r'\[Item\]([^\[]*)',config,re.I):
        values={k.lower():v.strip().strip('"') for k,v in re.findall(r'(\w+)\s*=\s*([^;]*);',block)}
        if float(values.get('probability','100%').rstrip('% '))<100:continue
        name=values['name'].lower();folder='data/database/skin_items/'
        model=re.search(r'ExportData\s*=\s*([^\s;]+)',read(folder+name+'.txt').decode('latin1'),re.I)[1]
        offset,rotation=([float(x) for x in values.get(k,'(0,0,0)').strip('() ').split(',')] for k in ('offset','rotation'))
        items.append((folder+name+'/',model,values['attachbone'].lower(),item_placement(rotation,offset)))
    return items


def pack(disc,source,out):
    out=out/'cast';out.mkdir(exist_ok=True,parents=True)
    stamp=out/'topology.version'
    version=TOPOLOGY_VERSION+'Original clothing textures v1, separate campaign weapons v1, smooth masks v1, worn items v1\n'
    current=stamp.is_file() and stamp.read_text()==version
    skins=set()
    for path in source.glob('*.json.gz'):
        skins.update(x['character_name'].lower() for x in json.load(gzip.open(path))['characters'])
    with (archive_root(disc)/'x_data.ras').open('rb') as f,mmap.mmap(f.fileno(),0,access=mmap.ACCESS_READ) as data:
        lookup={e.path.lower():e for e in ras.read_directory(data).entries}
        def read(path):return ras.member_bytes(data,lookup[path.lower()])
        errors=[]
        for skin in sorted(skins):
            if skin=='rat':
                # Its pigrat skeleton is independent of the human bone palette.
                continue
            dest=out/(skin+'.actor')
            if dest.is_file() and current:continue
            config=read('data/database/skins/'+skin+'.txt').decode('latin1')
            filenames=re.findall(r'[^\s;="]+\.kfs',config,re.I)
            folder='data/database/skins/'+skin+'/'
            matches=[k[:-4] for k in lookup if k.startswith(folder) and k.endswith('.skd')]
            if not matches:
                # Some character types refer to a shared skin folder.
                matches=[k[:-4] for k in lookup if k.endswith('.skd') and
                         any(PurePosixPath(n.replace(chr(92),'/')).stem.lower()==PurePosixPath(k).stem for n in filenames)]
            if not matches:
                errors.append((skin,'no matching skin'));continue
            src=PurePosixPath(matches[0]);temp=dest.with_suffix('.partial')
            try:
                pack_player(read,texture,temp,enemy=True,skin_model=(str(src.parent)+'/',src.name),
                            items=worn_items(config,read))
                temp.replace(dest)
            except (KeyError,ValueError,IndexError) as error:
                errors.append((skin,str(error)));temp.unlink(missing_ok=True)
        if errors:raise ValueError(errors)
        stamp.write_text(version)


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    for a in ('disc','source','out'):p.add_argument(a,type=Path)
    a=p.parse_args();pack(a.disc,a.source,a.out)
