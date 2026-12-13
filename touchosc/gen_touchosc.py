#!/usr/bin/env python3
"""Set de TouchOSC Mk1 para Selah Keys (iPad, horizontal).
Se dibuja en el marco horizontal 1024x768 y se guarda en el marco vertical de Mk1 (la app lo gira):
x' = 768 - y - h, y' = x, w' = h, h' = w; faderv->faderh, labelh->labelv, rotaryv->rotaryh.
La franja superior (barra de páginas de TouchOSC) queda libre: los controles empiezan en y=50.
Todo va por MIDI en el canal 16, según el mapa fijo de Selah Keys."""
import base64, io, zipfile
from xml.sax.saxutils import quoteattr
H=768; CH=16
TURN={'faderv':'faderh','labelh':'labelv','rotaryv':'rotaryh'}
b64=lambda s: base64.b64encode(s.encode('utf-8')).decode()
pages=[]; ctl=[]; uid=[0]
def nm(base):
    uid[0]+=1; return f'{base}{uid[0]}'
def add(kind,x,y,w,h,color,name,midi=None,**extra):
    k=TURN.get(kind,kind)
    a={'name':b64(nm(name)),'x':H-y-h,'y':x,'w':h,'h':w,'color':color}
    if k.startswith('label'):
        a['type']=k
    else:
        a.update(scalef='0.0',scalet='1.0',type=k)
    a.update(extra)
    s='<control '+' '.join(f'{kk}={quoteattr(str(v))}' for kk,v in a.items())+' >'
    if midi:
        t,num=midi
        s+=f'<midi var="x" type="{0 if t=="c" else 1}" channel="{CH}" data1="{num}" data2f="0" data2t="127" sysex="" />'
    s+='</control>'
    ctl.append(s)
def label(x,y,w,h,text,color='gray',size=16,bg=False):
    add('labelh',x,y,w,h,color,'txt',text=b64(text),size=size,background='true' if bg else 'false',outline='false')
def button(x,y,w,h,color,caption,note,state=False,size=16,capcolor='gray'):
    # state=True: el botón muestra el estado que devuelve Selah Keys (encendido/apagado)
    add('push',x,y,w,h,color,'btn',('n',note),local_off='true' if state else 'false')
    if caption: label(x,y,w,h,caption,capcolor,size)
def fader(x,y,w,h,color,cc):
    add('faderv',x,y,w,h,color,'fader',('c',cc),response='absolute',inverted='false',centered='false')
def rotary(x,y,w,h,color,cc):
    add('rotaryv',x,y,w,h,color,'knob',('c',cc),response='absolute',inverted='false',centered='false',norollover='true')
def page(name):
    global ctl; ctl=[]; pages.append((name,ctl))

# ---- Mapa fijo de Selah Keys (canal 16) ----
ON=lambda i:i; MUTE=lambda i:8+i; SOLO=lambda i:16+i; VOL=lambda i:20+i
AMB=lambda k:24+k; PART=lambda i:56+i; LOOP=lambda i:40+i; SONG=lambda i:104+i
SENDA=lambda i:80+i; SENDB=lambda i:88+i
N=dict(padPrev=36,padNext=37,fade=38,stop=39,metro=48,click=49,loopsOn=50,songPrev=51,songNext=52,panic=53,
       partPrev=54,partNext=55,tap=64,stopLoops=65,trUp=66,trDown=67,droneMute=68,fxAMute=69,fxBMute=70,masterMute=71,savePart=120,syncAll=121)
C=dict(droneVol=28,fxAVol=29,fxBVol=30,masterVol=31,droneA=96,droneB=97)
LAYERS=[('Capa 1','blue'),('Capa 2','blue'),('Capa 3','purple'),('Capa 4','purple'),
        ('Capa 5','yellow'),('Capa 6','orange'),('Capa 7','red'),('Capa 8','gray')]
KEYS=['C','C#','D','D#','E','F','F#','G','G#','A','A#','B']
PARTS=['Parte 1','Parte 2','Parte 3','Parte 4','Parte 5','Parte 6','Parte 7','Parte 8']
TOP=50; G=6

def header(title):
    label(6,TOP+4,470,40,title,'green',22)
    button(484,TOP,216,46,'gray','Sincronizar',N['syncAll'],size=16)
    button(708,TOP,100,46,'green','TAP',N['tap'],size=18,capcolor='green')
    button(816,TOP,202,46,'red','PÁNICO',N['panic'],size=22,capcolor='gray')

# ================= Página 1: En vivo =================
page('Vivo'); header('SELAH KEYS · EN VIVO')
y0=TOP+56; sw=63; x=6
for i,(n,c) in enumerate(LAYERS):
    button(x,y0,sw,42,c,'ON',ON(i),state=True,size=14,capcolor=c)
    fader(x,y0+48,sw,416,c,VOL(i))
    hw=(sw-4)//2
    button(x,y0+470,hw,32,'gray','M',MUTE(i),state=True,size=13)
    button(x+hw+4,y0+470,sw-hw-4,32,'yellow','S',SOLO(i),state=True,size=13,capcolor='yellow')
    label(x,y0+506,sw,24,n,c,13)
    x+=sw+G
x+=4
fader(x,y0,sw,500,'green',C['droneVol'])
label(x,y0+506,sw,24,'Pads','green',13); x+=sw+G
fader(x,y0,sw,500,'orange',C['masterVol']); label(x,y0+506,sw,24,'Master','orange',13)
# columna derecha
rx=708; rw=310; hw=(rw-G)//2
label(rx,y0,rw,18,'CANCIÓN','gray',12)
button(rx,y0+20,hw,62,'gray','« Anterior',N['songPrev'],size=18)
button(rx+hw+G,y0+20,hw,62,'green','Siguiente »',N['songNext'],size=18,capcolor='green')
label(rx,y0+90,rw,18,'PARTES','gray',12)
pw=(rw-3*G)//4
for i in range(8):
    button(rx+(i%4)*(pw+G),y0+110+(i//4)*54,pw,48,'green',str(i+1),PART(i),state=True,size=18)
button(rx,y0+218,hw,42,'gray','« Parte',N['partPrev'])
button(rx+hw+G,y0+218,hw,42,'gray','Parte »',N['partNext'])
label(rx,y0+266,rw,18,'TONO','gray',12)
button(rx,y0+286,hw,46,'gray','- ½ tono',N['trDown'],size=17)
button(rx+hw+G,y0+286,hw,46,'gray','+ ½ tono',N['trUp'],size=17)
button(rx,y0+340,hw,42,'gray','Metrónomo',N['metro'],state=True)
button(rx+hw+G,y0+340,hw,42,'gray','Click',N['click'],state=True)
button(rx,y0+390,hw,42,'blue','Loops ON',N['loopsOn'],state=True,capcolor='blue')
button(rx+hw+G,y0+390,hw,42,'red','Parar loops',N['stopLoops'],capcolor='red')
button(rx,y0+440,rw,42,'orange','Guardar parte',N['savePart'],capcolor='orange')
# pads abajo
py=644
label(6,py,64,112,'PADS','green',14)
kx=74; kw=(826-kx-11*5)//12
for k,name in enumerate(KEYS):
    button(kx+k*(kw+5),py,kw,116,'purple' if '#' in name else 'green',name,AMB(k),state=True,size=20)
button(834,py,88,116,'green','Fade',N['fade'],size=18,capcolor='green')
button(928,py,90,116,'red','Stop',N['stop'],size=18,capcolor='red')

# ================= Página 2: Mezcla =================
page('Mezcla'); header('SELAH KEYS · MEZCLA')
sw=(1012-11*G)//12; x=6; y0=TOP+56
def mixstrip(x,n,c,on=None,mute=None,solo=None,sa=None,sb=None,vol=None):
    y=y0
    if on is not None: button(x,y,sw,42,c,'ON',on,state=True,size=14,capcolor=c)
    y+=48
    if sa is not None:
        rotary(x+(sw-56)//2,y,56,56,c,sa); label(x,y+56,sw,16,'Reverb','gray',11)
        rotary(x+(sw-56)//2,y+76,56,56,c,sb); label(x,y+132,sw,16,'Delay','gray',11)
    y+=154
    fh=(y0+566)-y if mute is not None else (y0+604)-y
    fader(x,y,sw,fh,c,vol)
    if mute is not None:
        if solo is not None:
            hw=(sw-4)//2
            button(x,y0+572,hw,32,'gray','M',mute,state=True,size=13)
            button(x+hw+4,y0+572,sw-hw-4,32,'yellow','S',solo,state=True,size=13,capcolor='yellow')
        else:
            button(x,y0+572,sw,32,'gray','Mute',mute,state=True,size=13)
    label(x,y0+610,sw,24,n,c,13)
for i,(n,c) in enumerate(LAYERS):
    mixstrip(x,n,c,ON(i),MUTE(i),SOLO(i),SENDA(i),SENDB(i),VOL(i)); x+=sw+G
mixstrip(x,'Pads','green',None,N['droneMute'],None,C['droneA'],C['droneB'],C['droneVol']); x+=sw+G
mixstrip(x,'Reverb','pink',None,N['fxAMute'],None,None,None,C['fxAVol']); x+=sw+G
mixstrip(x,'Delay','brown',None,N['fxBMute'],None,None,None,C['fxBVol']); x+=sw+G
mixstrip(x,'Master','orange',None,N['masterMute'],None,None,None,C['masterVol'])
label(6,TOP+56+638,1012,22,'Reverb y Delay: perillas de envío de cada capa a FX A y FX B','gray',12)

# ================= Página: Sonidos A/B/C =================
page('Sonidos'); header('SELAH KEYS · SONIDOS A / B / C')
VARCC=lambda i,k:(2+i*3 if i<6 else 98+(i-6)*3)+k
y0=TOP+56; sw=(1012-7*G)//8
for i,(n,c) in enumerate(LAYERS):
    x=6+i*(sw+G)
    label(x,y0,sw,30,n,c,15)
    for k,L in enumerate('ABC'):
        add('push',x,y0+36+k*196,sw,188,c,'btn',('c',VARCC(i,k)),local_off='true')
        label(x,y0+36+k*196,sw,188,L,'gray',46)
label(6,TOP+56+628,1012,30,'El botón encendido es el sonido que suena en cada capa · se guarda en cada parte','gray',13)

# ================= Página 3: Pads y loops =================
page('Pads'); header('SELAH KEYS · PADS Y LOOPS')
y0=TOP+56
label(6,y0,400,40,'PADS ATMOSFÉRICOS','green',15)
button(474,y0,105,40,'gray','« Set',N['padPrev'])
button(585,y0,105,40,'gray','Set »',N['padNext'])
order=['C','D','E','F','G','A','C#','D#','F#','G#','A#','B']
kw=(684-5*8)//6
for j,name in enumerate(order):
    k=KEYS.index(name)
    button(6+(j%6)*(kw+8),y0+48+(j//6)*248,kw,240,'purple' if '#' in name else 'green',name,AMB(k),state=True,size=34)
button(6,y0+544,(684-8)//2,112,'green','Fade',N['fade'],size=26,capcolor='green')
button(6+(684-8)//2+8,y0+544,(684-8)//2,112,'red','Stop',N['stop'],size=26,capcolor='red')
fader(698,y0,80,628,'green',C['droneVol']); label(698,y0+632,80,24,'Volumen','green',12)
rx=786; rw=232; hw=(rw-8)//2
label(rx,y0,rw,18,'LOOPS','blue',12)
for i in range(8):
    button(rx+(i%2)*(hw+8),y0+22+(i//2)*92,hw,84,'blue',f'Loop {i+1}',LOOP(i),state=True,size=17,capcolor='blue')
button(rx,y0+392,hw,56,'blue','Loops ON',N['loopsOn'],state=True,capcolor='blue')
button(rx+hw+8,y0+392,hw,56,'red','Parar',N['stopLoops'],capcolor='red')
label(rx,y0+456,rw,18,'TIEMPO','gray',12)
button(rx,y0+476,hw,56,'gray','Metrónomo',N['metro'],state=True)
button(rx+hw+8,y0+476,hw,56,'gray','Click',N['click'],state=True)

# ================= Página 4: Setlist =================
page('Setlist'); header('SELAH KEYS · SETLIST')
y0=TOP+56
label(6,y0,600,18,'CANCIONES DEL SETLIST','gray',12)
sw4=(604-3*8)//4
for i in range(16):
    button(6+(i%4)*(sw4+8),y0+22+(i//4)*114,sw4,106,'green',str(i+1),SONG(i),state=True,size=30)
hw=(604-8)//2
button(6,y0+482,hw,130,'gray','« Canción anterior',N['songPrev'],size=20)
button(6+hw+8,y0+482,hw,130,'green','Canción siguiente »',N['songNext'],size=20,capcolor='green')
rx=618; rw=400; hw=(rw-8)//2
label(rx,y0,rw,18,'PARTES DE LA CANCIÓN','gray',12)
for i in range(8):
    button(rx+(i%2)*(hw+8),y0+22+(i//2)*96,hw,88,'green',PARTS[i],PART(i),state=True,size=20)
button(rx,y0+410,hw,56,'gray','« Parte',N['partPrev'],size=17)
button(rx+hw+8,y0+410,hw,56,'gray','Parte »',N['partNext'],size=17)
tw=(rw-16)//3
button(rx,y0+474,tw,56,'gray','- ½ tono',N['trDown'])
button(rx+tw+8,y0+474,tw,56,'gray','+ ½ tono',N['trUp'])
button(rx+2*(tw+8),y0+474,tw,56,'orange','Guardar parte',N['savePart'],capcolor='orange',size=14)
button(rx,y0+538,hw,56,'gray','Metrónomo',N['metro'],state=True)
button(rx+hw+8,y0+538,hw,56,'gray','Click',N['click'],state=True)

# ---- escribir ----
xml='<?xml version="1.0" encoding="UTF-8"?><layout version="15" mode="1" orientation="horizontal">'
for name,cs in pages:
    xml+=f'<tabpage name="{b64(name)}" scalef="0.0" scalet="1.0" >'+''.join(cs)+'</tabpage>'
xml+='</layout>'
open('index.xml','w',encoding='utf-8').write(xml)
buf=io.BytesIO()
with zipfile.ZipFile(buf,'w',zipfile.ZIP_DEFLATED) as z: z.writestr('index.xml',xml)
open('Selah Keys.touchosc','wb').write(buf.getvalue())
print('controles por página:',[len(c) for _,c in pages])
