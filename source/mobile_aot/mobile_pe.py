"""Restricted metadata adapter for a hash-pinned GOG PE. No instruction bytes stored."""
import pefile
import struct
from types import SimpleNamespace as NS

def parse(path):
    with pefile.PE(path,fast_load=True) as pe:
        opt=pe.OPTIONAL_HEADER
        base=opt.ImageBase
        sections=[NS(name=s.Name.rstrip(b'\0').decode(),virtual_address=s.VirtualAddress,
                     virtual_size=s.Misc_VirtualSize,offset=s.PointerToRawData,
                     size=s.SizeOfRawData,characteristics=s.Characteristics) for s in pe.sections]
        pe.parse_data_directories(directories=[1,9])
        imports=[NS(name=d.dll.decode(),entries=[
            NS(iat_address=i.address-base,is_ordinal=i.ordinal is not None,ordinal=i.ordinal,
               name=i.name.decode() if i.name else '') for i in d.imports]) for d in pe.DIRECTORY_ENTRY_IMPORT]
        tls=pe.DIRECTORY_ENTRY_TLS.struct
        if opt.DATA_DIRECTORY[0].Size or (tls.AddressOfCallBacks and pe.get_qword_at_rva(tls.AddressOfCallBacks-base)):
            raise ValueError("Unexpected exports/TLS callbacks")
        table=opt.DATA_DIRECTORY[5]
        data=pe.get_data(table.VirtualAddress,table.Size)
        def blocks():
            pos=0
            while pos<len(data):
                page,n=struct.unpack_from('<II',data,pos)
                if n<8 or n%2 or pos+n>len(data):raise ValueError("Invalid relocation size")
                entries=[NS(type='DIR64',address=page+(x&4095)) for (x,) in
                         struct.iter_unpack('<H',data[pos+8:pos+n]) if x>>12==10]
                yield NS(entries=entries)
                pos+=n
        return NS(optional_header=NS(imagebase=base,addressof_entrypoint=opt.AddressOfEntryPoint,
                                     sizeof_image=opt.SizeOfImage), sections=sections,imports=imports,
                  has_exports=False,has_relocations=True,relocations=blocks(),has_tls=True,
                  tls=NS(addressof_raw_data=(tls.StartAddressOfRawData,tls.EndAddressOfRawData),
                         addressof_index=tls.AddressOfIndex,callbacks=[],sizeof_zero_fill=tls.SizeOfZeroFill))
