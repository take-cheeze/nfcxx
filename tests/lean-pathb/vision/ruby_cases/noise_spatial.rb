# noise, spectra, spatial
%w[gray yuv420p].each do |fmt|
  ["bitplanenoise=filter=1", "bitplanenoise=bitplane=3:filter=1", "pp7=qp=5", "pp7=qp=20:mode=hard", "pp7=qp=9:mode=soft", "nlmeans=r=5:p=3",
   "nlmeans=s=3.5:r=7:pc=5:rc=3", "vaguedenoiser", "vaguedenoiser=threshold=5:method=hard:nsteps=2:percent=40",
   "vaguedenoiser=method=soft:planes=1", "deblock", "deblock=filter=weak:block=4", "deblock=block=6:alpha=.3:beta=.2:gamma=.2:delta=.2",
   "bilateral", "bilateral=sigmaS=3:sigmaR=.3:planes=7", "dblur", "dblur=angle=135:radius=12", "dblur=angle=270:radius=300",
   "fftdnoiz=sigma=3:block=16", "fftdnoiz=sigma=8:method=hard:amount=.5:block=8:overlap=.3", "fftfilt",
   "fftfilt=dc_Y=3:weight_Y='1+squish(1-(Y+X)/20)'"].each { |g| CASES << cmd("40x32", fmt, g) }
end
%w[yuv420p yuv444p].each do |fmt|
  ["hqdn3d", "hqdn3d=1.5:1:3:2", "owdenoise", "owdenoise=depth=10:ls=4.5:cs=2"].each { |g| CASES << cmd("40x32", fmt, g) }
end
CASES.concat([
  cmd("40x32", "gbrp", "dctdnoiz=sigma=4.5"), cmd("40x32", "rgb24", "dctdnoiz=30"), cmd("40x32", "gbrp", "deblock=block=16"),
  cmd("40x32", "gray", "deblock=block=64"), cmd("40x6", "gray", "deblock"), cmd("6x40", "gray", "deblock"),
  cmd("40x32", "gray", "split[a][b];[b]vflip[c];[a][c]convolve"),
  cmd("40x32", "gray", "split[a][b];[b]negate[c];[a][c]convolve=noise=.5", "-filter_complex"),
  cmd("40x32", "gray", "split[a][b];[b]crop=20:16[c];[a][c]xcorrelate", "-filter_complex"),
  cmd("40x32", "yuv420p", "split[a][b];[b]crop=20:16[c];[a][c]xcorrelate=planes=1", "-filter_complex"),
  cmd("40x32", "gray", "removelogo=LOGO"), cmd("40x32", "yuv420p", "removelogo=LOGO"),
  cmd("44x44", "gray", "fftdnoiz"), cmd("44x44", "gray", "nlmeans"), cmd("44x44", "yuv444p", "fftdnoiz=sigma=5:planes=5"),
  # refusals
  cmd("40x32", "gray", "pp7"), cmd("40x32", "gray", "bitplanenoise"), cmd("40x32", "gray", "nlmeans=r=31"),
  cmd("40x32", "gray", "vaguedenoiser=type=bayes"), cmd("40x32", "gray", "deblock=block=4"), cmd("40x32", "gray", "bilateral=sigmaR=0"),
  cmd("40x32", "gray", "fftdnoiz"), cmd("40x32", "gray", "fftdnoiz=block=12"), cmd("40x32", "gbrp", "dctdnoiz=overlap=3"),
  cmd("40x32", "gray", "fftfilt=weight_Y=N")
])
