import sys
a,b=(open(x,'rb').read() for x in sys.argv[1:3]); F=700*700*4; T=['upright','turned 17','turned 90','mirrored','tilted','perspective']; S=[1,3,1.25,.5,.07]; O=['whole','half','third']; bad=0
assert len(a)==len(b)==F*90,(len(a),len(b))
for i in range(90):
    x=a[i*F:(i+1)*F]; y=b[i*F:(i+1)*F]
    if x!=y: d=[abs(p-q) for p,q in zip(x,y) if p!=q]; bad+=1; print('%s, scale %s, offset %s: %d values differ, by up to %d'%(T[i//15],S[i//3%5],O[i%3],len(d),max(d)))
print(90-bad,'of 90 scenes the same, byte for byte')
