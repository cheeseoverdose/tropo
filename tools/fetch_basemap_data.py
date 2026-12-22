#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Tramper Nav Basic Authors
# Copyright (c) 2026 The Tropo Authors
"""Fetches what tools/gen_basemap.py builds the North Island basemap from (docs/spec/navigate.md 7), into a folder:

  ne/*.geojson   Natural Earth 10 m layers (public domain), from its GitHub repository
  dem.tif        heights over the region in degrees (EPSG:4326, 0.0025 degree), from LINZ's New Zealand
                 Contour-Interpolated 8m DEM on the nz-elevation bucket (Registry of Open Data on AWS; Toitu Te Whenua
                 LINZ, CC BY 4.0), each tile read at an eighth of its resolution
  land.tif       where that DEM has land (1) and sea (0), 0.0008 degree (about 80 m): the coast
  peaks.csv      the Gazetteer's peaks, hills, mountains and volcanoes in the region with heights read from the 8 m
                 tiles (the highest within 150 m; the 64 m height where the time for the 8 m reads ran out)
  summits.csv    the high points of the DEM, named or not: each with its prominence (how far it stands above the col
                 that joins it to higher ground), its height and place read again from the 8 m tiles where time allows
  towns.csv      the Gazetteer's towns and cities in the region (New Zealand Gazetteer, Toitu Te Whenua LINZ, CC BY 4.0)
  huts.geojson   DOC Huts (Department of Conservation, CC BY 4.0), from DOC's open data services
  tracks.geojson DOC's walking and tramping tracks in the region (DOC Walking Experiences, else DOC Tracks; Department
                 of Conservation, CC BY 4.0), from the same services
  sources.txt    which sources each file came from

Needs the network, rasterio, shapely and numpy: the Map data workflow (.github/workflows/map-data.yml) runs it.

  fetch_basemap_data.py OUT_DIR
"""
import csv
import io
import json
import math
import os
import sys
import urllib.parse
import urllib.request

NE = 'https://raw.githubusercontent.com/nvkelso/natural-earth-vector/master/geojson/'
NE_LAYERS = ['ne_10m_land', 'ne_10m_lakes', 'ne_10m_rivers_lake_centerlines', 'ne_10m_roads',
	     'ne_10m_populated_places_simple', 'ne_10m_geography_regions_elevation_points']
ELEV = 'https://nz-elevation.s3.ap-southeast-2.amazonaws.com/'
DEM_8M = ELEV + 'new-zealand/new-zealand-contour/dem_8m/2193/collection.json'
GAZ = 'https://gazetteer.linz.govt.nz/gaz.csv'
DOC_HUTS_ITEM = '7f7321caf77b4101b9573db4575dd794'
DOC_HUTS = [
	# the ArcGIS item's feature service, then the open data hub's API, then DOC's own map server
	('item', 'https://www.arcgis.com/sharing/rest/content/items/%s?f=json' % DOC_HUTS_ITEM),
	('hub', 'https://doc-deptconservation.opendata.arcgis.com/api/v3/datasets/%s_0' % DOC_HUTS_ITEM),
	('layer', 'https://mapserver.doc.govt.nz/arcgis/rest/services/DTO/Huts/MapServer/0'),
	('file', 'https://doc-deptconservation.opendata.arcgis.com/datasets/%s_0.geojson' % DOC_HUTS_ITEM),
]
# DOC's tracks: the Walking Experiences item, then an item of DOC's of one of these titles, then DOC's map server
DOC_TRACKS_ITEMS = ['e3f63067394a46238c92f9aed63ff78b']
DOC_TRACKS_TITLES = ['DOC Walking Experiences', 'DOC Tracks']
DOC_TRACKS_SERVER = 'https://mapserver.doc.govt.nz/arcgis/rest/services/DTO/AllTracks/MapServer'
ARCGIS = 'https://www.arcgis.com/sharing/rest/'
BOX = (172.55, -41.70, 178.70, -34.35)	# west, south, east, north: tools/gen_basemap.py's REGION_BOX
RES = 0.0025				# the DEM's degrees a pixel
LAND_RES = 0.0008			# the land mask's
DECIMATE = 8				# 8 m tiles read at 64 m
PEAK_TYPES = ('peak', 'mountain', 'volcano', 'hill')
TOWN_TYPES = ('town', 'city')
PEAK_MIN_M = 100			# named peaks lower than this on the coarse DEM are left out
SUMMIT_MIN_PROM = 30			# meters: a high point stands at least this far above its col (on the coarse DEM)
SUMMIT_MAX = 12000			# the most high points kept, the most prominent
FINE_BUDGET_S = 1800			# seconds for the 8 m reads: the named peaks, then the high points, the higher first

sources = []


def get(url, binary=False, tries=3):
	last = None
	for _ in range(tries):
		try:
			req = urllib.request.Request(url, headers={'User-Agent': 'tropo map data'})
			with urllib.request.urlopen(req, timeout=180) as r:
				data = r.read()
				return data if binary else data.decode('utf-8-sig')
		except Exception as e:	# noqa: BLE001 (any failure: try again, then say which)
			last = e
	raise RuntimeError('%s: %s' % (url, last))


def log(*a):
	print(*a, flush=True)


def inside(lon, lat):
	w, s, e, n = BOX
	return w <= lon <= e and s <= lat <= n


def natural_earth(out):
	os.makedirs(os.path.join(out, 'ne'), exist_ok=True)
	for n in NE_LAYERS:
		data = get(NE + n + '.geojson', binary=True)
		with open(os.path.join(out, 'ne', n + '.geojson'), 'wb') as f:
			f.write(data)
		log('natural earth: %s %d bytes' % (n, len(data)))
	sources.append('ne/: Natural Earth 10 m (public domain), ' + NE)


def stac(url):
	return json.loads(get(url))


def dem_collection():
	"""The 8 m DEM's STAC collection: its known place, else the first 8 m DEM in the bucket's catalog"""
	try:
		return DEM_8M, stac(DEM_8M)
	except Exception as e:	# noqa: BLE001
		log('elevation: %s: %s; looking in the catalog' % (DEM_8M, e))
	cat = stac(ELEV + 'catalog.json')
	for l in cat.get('links', []):
		href = l.get('href', '')
		if l.get('rel') == 'child' and 'dem_8m' in href:
			url = urllib.parse.urljoin(ELEV + 'catalog.json', href)
			return url, stac(url)
	raise RuntimeError('no 8 m DEM collection in the catalog')


def env():
	import rasterio
	return rasterio.Env(GDAL_DISABLE_READDIR_ON_OPEN='EMPTY_DIR', CPL_VSIL_CURL_ALLOWED_EXTENSIONS='.tif,.tiff',
			    GDAL_HTTP_MAX_RETRY='4', GDAL_HTTP_RETRY_DELAY='2', AWS_NO_SIGN_REQUEST='YES')


def grid(res):
	w, s, e, n = BOX
	return int(math.ceil((n - s) / res)), int(math.ceil((e - w) / res))


def paste(mosaic, res, a, t, crs, bbox, resampling):
	"""A tile (a, its transform t and crs) into the mosaic of res degrees, where the mosaic has nothing yet: the tile
	is warped into a window round its box (bbox, degrees)"""
	import numpy as np
	from rasterio.transform import from_origin
	from rasterio.warp import reproject
	w, s, e, n = BOX
	c0 = max(0, int((bbox[0] - w) / res) - 2)
	c1 = min(mosaic.shape[1], int(math.ceil((bbox[2] - w) / res)) + 2)
	r0 = max(0, int((n - bbox[3]) / res) - 2)
	r1 = min(mosaic.shape[0], int(math.ceil((n - bbox[1]) / res)) + 2)
	if c0 >= c1 or r0 >= r1:
		return
	part = np.full((r1 - r0, c1 - c0), np.nan, dtype='float32')
	reproject(a, part, src_transform=t, src_crs=crs, dst_transform=from_origin(w + c0 * res, n - r0 * res, res, res),
		  dst_crs='EPSG:4326', src_nodata=np.nan, dst_nodata=np.nan, resampling=resampling)
	view = mosaic[r0:r1, c0:c1]
	fill = np.isnan(view) & ~np.isnan(part)
	view[fill] = part[fill]


def dem(out):
	import numpy as np
	import rasterio
	from rasterio.enums import Resampling
	from rasterio.transform import from_origin
	from rasterio.warp import transform_bounds
	coll_url, coll = dem_collection()
	items = [urllib.parse.urljoin(coll_url, l['href']) for l in coll.get('links', []) if l.get('rel') == 'item']
	log('elevation: %s (%s), %d tiles' % (coll.get('title'), coll.get('license'), len(items)))
	w, s, e, n = BOX
	mosaic = np.full(grid(RES), np.nan, dtype='float32')
	top = np.full(grid(RES), np.nan, dtype='float32')	# the highest 64 m pixel: a peak's height, near enough to rank
	land = np.full(grid(LAND_RES), np.nan, dtype='float32')	# land's share of a pixel; NaN: no tile
	dst_t = from_origin(w, n, RES, RES)
	tiles = []
	nodata_seen = set()
	with env():
		for k, item_url in enumerate(items):
			item = stac(item_url)
			bb = item.get('bbox')
			if bb and (bb[2] < w or bb[0] > e or bb[3] < s or bb[1] > n):
				continue
			asset = next((a for a in item.get('assets', {}).values()
				      if a.get('href', '').endswith(('.tiff', '.tif'))), None)
			if asset is None:
				continue
			href = urllib.parse.urljoin(item_url, asset['href'])
			with rasterio.open(href) as src:
				nodata_seen.add(src.nodata)
				h, wd = max(1, src.height // DECIMATE), max(1, src.width // DECIMATE)
				a = src.read(1, out_shape=(h, wd), resampling=Resampling.average, masked=True)
				a = a.astype('float32').filled(np.nan)
				a[a < -100.0] = np.nan	# a sea value the file doesn't call no data
				t = src.transform * src.transform.scale(src.width / wd, src.height / h)
				box4326 = transform_bounds(src.crs, 'EPSG:4326', *src.bounds)
				paste(mosaic, RES, a, t, src.crs, box4326, Resampling.average)
				paste(top, RES, a, t, src.crs, box4326, Resampling.max)
				# land where the DEM has a height above the sea; the sea is no data or 0 (known, so 0, not NaN)
				ind = np.where(np.isnan(a) | (a <= 0.0), 0.0, 1.0).astype('float32')
				paste(land, LAND_RES, ind, t, src.crs, box4326, Resampling.average)
				tiles.append((href, src.crs.to_string(), tuple(src.bounds)))
			if len(tiles) % 20 == 1:
				log('elevation: %d tiles read (item %d of %d)' % (len(tiles), k + 1, len(items)))
	log('elevation: %d tiles in the region, %d of %d pixels with a height, highest %.0f m' %
	    (len(tiles), int((~np.isnan(mosaic)).sum()), mosaic.size, float(np.nanmax(mosaic))))
	log('elevation: the tiles\' no-data values %s, lowest height %.1f m' % (sorted(map(str, nodata_seen)),
	    float(np.nanmin(mosaic))))
	with rasterio.open(os.path.join(out, 'dem.tif'), 'w', driver='GTiff', width=mosaic.shape[1],
			   height=mosaic.shape[0], count=1, dtype='float32', crs='EPSG:4326', transform=dst_t,
			   nodata=float('nan'), compress='deflate') as d:
		d.write(mosaic, 1)
	mask = (np.nan_to_num(land, nan=0.0) >= 0.5).astype('uint8')
	log('elevation: land mask %d x %d, %d land pixels' % (mask.shape[1], mask.shape[0], int(mask.sum())))
	with rasterio.open(os.path.join(out, 'land.tif'), 'w', driver='GTiff', width=mask.shape[1], height=mask.shape[0],
			   count=1, dtype='uint8', crs='EPSG:4326', transform=from_origin(w, n, LAND_RES, LAND_RES),
			   compress='deflate') as d:
		d.write(mask, 1)
	del land, mask
	mosaic = top	# for the peaks from here on
	sources.append('dem.tif: %s (Toitu Te Whenua LINZ, %s), %s' % (coll.get('title'), coll.get('license'), coll_url))
	return tiles, mosaic, dst_t


def coarse_height(mosaic, t, lon, lat):
	import numpy as np
	c, r = int((lon - t.c) / t.a), int((lat - t.f) / t.e)
	win = mosaic[max(0, r - 1):r + 2, max(0, c - 1):c + 2]
	return None if win.size == 0 or np.all(np.isnan(win)) else float(np.nanmax(win))


def fine_points(points, tiles, deadline, half_px=19, move=False):
	"""The highest 8 m pixel within half_px pixels of each point (key, lon, lat), the points in order of importance:
	{key: (height, lon, lat)}, the place the point's own unless move (then the pixel's, if it isn't on the window's
	edge: a slope up to higher ground beyond). Each tile is opened once and read for all its points, the tiles with the
	more important points first, until the deadline (time.monotonic())"""
	import time
	import numpy as np
	import rasterio
	from rasterio.warp import transform as wtransform
	from rasterio.windows import Window
	by_crs = {}
	for href, crs, b in tiles:
		by_crs.setdefault(crs, []).append((href, b))
	jobs = {}	# href: [(rank, key, x, y, lon, lat)]
	for crs, ts in by_crs.items():
		xs, ys = wtransform('EPSG:4326', crs, [p[1] for p in points], [p[2] for p in points])
		for rank, (p, x, y) in enumerate(zip(points, xs, ys)):
			for href, b in ts:
				if b[0] <= x <= b[2] and b[1] <= y <= b[3]:
					jobs.setdefault(href, []).append((rank, p[0], x, y, p[1], p[2]))
					break
	out, taken = {}, set()
	with env():
		for href in sorted(jobs, key=lambda h: min(j[0] for j in jobs[h])):
			if time.monotonic() > deadline:
				break
			with rasterio.open(href) as src:
				crs = src.crs
				for rank, key, x, y, lon, lat in jobs[href]:
					if key in taken:
						continue	# on two tiles' edges: read once
					r, c = src.index(x, y)
					full = Window(c - half_px, r - half_px, 2 * half_px + 1, 2 * half_px + 1)
					win = full.intersection(Window(0, 0, src.width, src.height))
					a = src.read(1, window=win, masked=True)
					if a.count() == 0:
						continue
					taken.add(key)
					h = float(a.max())
					if move:
						i, j = np.unravel_index(int(np.argmax(a.filled(-1e9))), a.shape)
						edge = min(i, j, a.shape[0] - 1 - i, a.shape[1] - 1 - j) < 2
						if not edge:
							px, py = src.xy(win.row_off + i, win.col_off + j)
							(lon,), (lat,) = wtransform(crs, 'EPSG:4326', [px], [py])
						else:	# the highest pixel near the middle, where the point is
							m = half_px // 2
							ci, cj = r - win.row_off, c - win.col_off
							a2 = a[max(0, ci - m):ci + m + 1, max(0, cj - m):cj + m + 1]
							if a2.count() > 0:
								h = float(a2.max())
					out[key] = (int(round(h)), lon, lat)
	return out


def place_names():
	"""(name, type, lat, lon) of every peak and town in the region: the Gazetteer, else GeoNames"""
	try:
		text = get(GAZ)
		rows = list(csv.DictReader(io.StringIO(text)))
		if not rows:
			raise RuntimeError('empty')
		keys = list(rows[0].keys())
		low = {k.lower(): k for k in keys}
		k_lat, k_lon = low.get('crd_latitude'), low.get('crd_longitude')
		k_type, k_name, k_status = low.get('feat_type'), low.get('name'), low.get('status')
		if not (k_lat and k_lon and k_type and k_name):
			raise RuntimeError('columns %s' % keys)
		log('gazetteer: %d names, columns %s' % (len(rows), keys))
		types, out = {}, []
		for r in rows:
			try:
				lat, lon = float(r[k_lat]), float(r[k_lon])
			except (TypeError, ValueError):
				continue
			if not inside(lon, lat):
				continue
			t = (r[k_type] or '').strip()
			types[t] = types.get(t, 0) + 1
			status = (r.get(k_status) or '') if k_status else ''
			if 'discontinued' in status.lower() or 'replaced' in status.lower():
				continue
			out.append((r[k_name], t, lat, lon))
		log('gazetteer: feature types in the region: %s' % sorted(types.items(), key=lambda x: -x[1])[:60])
		sources.append('peaks.csv, towns.csv: New Zealand Gazetteer (Toitu Te Whenua LINZ, CC BY 4.0), ' + GAZ)
		return out
	except Exception as e:	# noqa: BLE001
		log('gazetteer: FAILED: %s; GeoNames instead' % e)
	import zipfile
	data = get('https://download.geonames.org/export/dump/NZ.zip', binary=True)
	z = zipfile.ZipFile(io.BytesIO(data))
	codes = {'PK': 'Peak', 'PKS': 'Peak', 'MT': 'Mountain', 'MTS': 'Mountain', 'HLL': 'Hill', 'HLLS': 'Hill',
		 'VLC': 'Volcano', 'PPLC': 'City', 'PPLA': 'City', 'PPLA2': 'Town', 'PPL': 'Town'}
	out = []
	for line in z.read('NZ.txt').decode('utf-8').splitlines():
		f = line.split('\t')
		if len(f) < 15 or f[7] not in codes:
			continue
		lat, lon = float(f[4]), float(f[5])
		if inside(lon, lat) and (f[7] not in ('PPL', 'PPLA2') or int(f[14] or 0) >= 1000):
			out.append((f[1], codes[f[7]], lat, lon))
	sources.append('peaks.csv, towns.csv: GeoNames (CC BY 4.0), https://download.geonames.org/export/dump/NZ.zip')
	return out


def peaks_and_towns(out, tiles, mosaic, t, deadline):
	import time
	names = place_names()
	peaks, towns = [], []
	for name, typ, lat, lon in names:
		if typ.lower() in PEAK_TYPES:
			h = coarse_height(mosaic, t, lon, lat)
			if h is not None and h >= PEAK_MIN_M:
				peaks.append((name, typ, lat, lon, h))
		elif typ.lower() in TOWN_TYPES:
			towns.append((name, typ, lat, lon))
	peaks.sort(key=lambda p: -p[4])
	t0 = time.monotonic()
	fine = fine_points([(i, p[3], p[2]) for i, p in enumerate(peaks)], tiles, deadline)
	log('names: %d peaks from %d m on the coarse DEM, %d read at 8 m in %.0f s, %d towns' % (len(peaks), PEAK_MIN_M,
	    len(fine), time.monotonic() - t0, len(towns)))
	heights = []
	with open(os.path.join(out, 'peaks.csv'), 'w', newline='', encoding='utf-8') as f:
		wr = csv.writer(f)
		wr.writerow(['name', 'feat_type', 'crd_latitude', 'crd_longitude', 'height', 'fine'])
		for i, (name, typ, lat, lon, h) in enumerate(peaks):
			if i in fine:
				h = fine[i][0]
			heights.append((name, int(round(h))))
			wr.writerow([name, typ, '%.6f' % lat, '%.6f' % lon, int(round(h)), 1 if i in fine else 0])
	with open(os.path.join(out, 'towns.csv'), 'w', newline='', encoding='utf-8') as f:
		wr = csv.writer(f)
		wr.writerow(['name', 'feat_type', 'crd_latitude', 'crd_longitude'])
		for name, typ, lat, lon in towns:
			wr.writerow([name, typ, '%.6f' % lat, '%.6f' % lon])
	top = sorted(heights, key=lambda x: -x[1])[:20]
	log('names: highest %s' % ', '.join('%s %d' % x for x in top))


def prominence(h):
	"""Every high point of a height grid (NaN or <= 0: sea) and its prominence, by flooding down from the top: pixels
	taken highest first join the land already taken next to them; where two pieces meet, the one with the lower top
	ends there, its prominence its top less this pixel's height. [(prominence, row, col)]"""
	import numpy as np
	rows, cols = h.shape
	flat = np.nan_to_num(h, nan=-1.0).ravel()
	idx = np.flatnonzero(flat > 0)
	order = idx[np.argsort(-flat[idx], kind='stable')].tolist()
	H = flat.tolist()
	parent = {}
	top = {}	# a piece's root: its highest pixel
	out = []

	def find(x):
		r = x
		while parent[r] != r:
			r = parent[r]
		while parent[x] != r:
			parent[x], x = r, parent[x]
		return r
	for p in order:
		r, c = divmod(p, cols)
		roots = set()
		for dr in (-1, 0, 1):
			rr = r + dr
			if rr < 0 or rr >= rows:
				continue
			for dc in (-1, 0, 1):
				cc = c + dc
				if (dr or dc) and 0 <= cc < cols:
					q = rr * cols + cc
					if q in parent:
						roots.add(find(q))
		if not roots:
			parent[p] = p
			top[p] = p
			continue
		best = max(roots, key=lambda k: H[top[k]])
		for k in roots:
			if k != best:
				out.append((H[top[k]] - H[p], top[k]))
				parent[k] = best
		parent[p] = best
	for k in {find(q) for q in list(top)}:
		out.append((H[top[k]], top[k]))		# an island's highest point: all of it
	return [(pr, q // cols, q % cols) for pr, q in out]


def summits(out, tiles, mosaic, t, deadline):
	"""The DEM's high points from SUMMIT_MIN_PROM m of prominence, the SUMMIT_MAX most prominent, their heights and
	places read again at 8 m as time allows"""
	import time
	t0 = time.monotonic()
	pts = [p for p in prominence(mosaic) if p[0] >= SUMMIT_MIN_PROM]
	pts.sort(key=lambda p: -p[0])
	pts = pts[:SUMMIT_MAX]
	rows = []
	for pr, r, c in pts:
		lon, lat = t.c + (c + 0.5) * t.a, t.f + (r + 0.5) * t.e
		if inside(lon, lat):
			rows.append((pr, lon, lat, float(mosaic[r, c])))
	log('summits: %d from %d m of prominence in %.0f s' % (len(rows), SUMMIT_MIN_PROM, time.monotonic() - t0))
	t0 = time.monotonic()
	fine = fine_points([(i, p[1], p[2]) for i, p in enumerate(rows)], tiles, deadline, half_px=24, move=True)
	log('summits: %d read at 8 m in %.0f s' % (len(fine), time.monotonic() - t0))
	with open(os.path.join(out, 'summits.csv'), 'w', newline='', encoding='utf-8') as f:
		wr = csv.writer(f)
		wr.writerow(['latitude', 'longitude', 'height', 'prominence', 'fine'])
		for i, (pr, lon, lat, h) in enumerate(rows):
			if i in fine:
				h, lon, lat = fine[i]
			wr.writerow(['%.6f' % lat, '%.6f' % lon, int(round(h)), int(round(pr)), 1 if i in fine else 0])
	sources.append('summits.csv: from dem.tif\'s tiles (Toitu Te Whenua LINZ, CC BY 4.0)')


def query_layer(url, box=None):
	"""Every feature of an ArcGIS layer as GeoJSON in degrees (those meeting box, if given), a page at a time"""
	feats, offset = [], 0
	where = {}
	if box:
		where = {'geometry': '%f,%f,%f,%f' % box, 'geometryType': 'esriGeometryEnvelope', 'inSR': '4326',
			 'spatialRel': 'esriSpatialRelIntersects'}
	while True:
		q = url.rstrip('/') + '/query?' + urllib.parse.urlencode(dict(where, **{'where': '1=1', 'outFields': '*',
			'outSR': '4326', 'f': 'geojson', 'resultOffset': offset, 'resultRecordCount': 1000}))
		page = json.loads(get(q))
		if 'error' in page:
			raise RuntimeError(json.dumps(page['error'])[:300])
		got = page.get('features', [])
		feats += got
		more = page.get('exceededTransferLimit') or page.get('properties', {}).get('exceededTransferLimit')
		if not got or (len(got) < 1000 and not more):
			return feats
		offset += len(got)


def huts(out):
	feats, used = None, None
	for how, url in DOC_HUTS:
		try:
			if how == 'item':
				svc = json.loads(get(url)).get('url')
				if not svc:
					raise RuntimeError('no service URL')
				svc = svc.rstrip('/')
				feats = query_layer(svc if svc[-1].isdigit() else svc + '/0')
			elif how == 'hub':
				svc = json.loads(get(url)).get('data', {}).get('attributes', {}).get('url')
				if not svc:
					raise RuntimeError('no service URL')
				feats = query_layer(svc)
			elif how == 'layer':
				feats = query_layer(url)
			else:
				feats = json.loads(get(url)).get('features', [])
			used = url
			break
		except Exception as e:	# noqa: BLE001
			log('huts: %s: %s' % (url, e))
	if not feats:
		raise RuntimeError('no source answered')
	keep = [f for f in feats if f.get('geometry') and f['geometry'].get('type') == 'Point' and
		inside(*f['geometry']['coordinates'][:2])]
	log('huts: %d from %s, %d in the box; fields %s' % (len(feats), used, len(keep), sorted(feats[0]['properties'])))
	cats = {}
	for f in keep:
		p = f['properties']
		k = (p.get('status') or p.get('Status'), p.get('category') or p.get('Category'))
		cats[k] = cats.get(k, 0) + 1
	log('huts: (status, category): %s' % sorted(cats.items(), key=lambda x: -x[1]))
	with open(os.path.join(out, 'huts.geojson'), 'w', encoding='utf-8') as f:
		json.dump({'type': 'FeatureCollection', 'features': keep}, f)
	sources.append('huts.geojson: DOC Huts (Department of Conservation, CC BY 4.0), ' + used)


def item_layers(item_id):
	"""The layers of an ArcGIS item: a feature or map service's, or a web map's"""
	base = ARCGIS + 'content/items/' + item_id
	it = json.loads(get(base + '?f=json'))
	log('tracks: item %s: %s (%s)' % (item_id, it.get('title'), it.get('type')))
	if it.get('url'):
		svc = it['url'].rstrip('/')
		if svc.split('/')[-1].isdigit():
			return [svc]
		info = json.loads(get(svc + '?f=json'))
		return [svc + '/%d' % l['id'] for l in info.get('layers', [])]
	if it.get('type') == 'Web Map':
		data = json.loads(get(base + '/data?f=json'))
		return [l['url'] for l in data.get('operationalLayers', []) if l.get('url')]
	return []


def track_layers():
	"""Candidate layers for DOC's tracks, the likeliest first"""
	for item in DOC_TRACKS_ITEMS:
		try:
			yield from item_layers(item)
		except Exception as e:	# noqa: BLE001
			log('tracks: item %s: %s' % (item, e))
	try:
		org = json.loads(get(ARCGIS + 'content/items/%s?f=json' % DOC_HUTS_ITEM)).get('orgId')
		for title in DOC_TRACKS_TITLES:
			q = 'title:"%s"' % title + (' AND orgid:%s' % org if org else '')
			res = json.loads(get(ARCGIS + 'search?' + urllib.parse.urlencode({'q': q, 'f': 'json', 'num': 20})))
			for r in res.get('results', []):
				if r.get('url') and r.get('title', '').strip().lower() == title.lower():
					yield from item_layers(r['id'])
	except Exception as e:	# noqa: BLE001
		log('tracks: search: %s' % e)
	try:
		info = json.loads(get(DOC_TRACKS_SERVER + '?f=json'))
		for l in info.get('layers', []):
			yield DOC_TRACKS_SERVER + '/%d' % l['id']
	except Exception as e:	# noqa: BLE001
		log('tracks: %s: %s' % (DOC_TRACKS_SERVER, e))


def line_km(geom):
	parts = geom['coordinates'] if geom['type'] == 'MultiLineString' else [geom['coordinates']]
	km = 0.0
	for part in parts:
		for (x0, y0), (x1, y1) in zip(part, part[1:]):
			km += math.hypot((x1 - x0) * 111.2 * math.cos(math.radians(y0)), (y1 - y0) * 111.2)
	return km


def tracks(out):
	"""The first candidate layer of lines with features in the region"""
	seen = set()
	for url in track_layers():
		if url in seen:
			continue
		seen.add(url)
		try:
			info = json.loads(get(url + '?f=json'))
			if info.get('geometryType') != 'esriGeometryPolyline':
				log('tracks: %s: %s, %s: not lines' % (url, info.get('name'), info.get('geometryType')))
				continue
			feats = [f for f in query_layer(url, BOX) if f.get('geometry') and
				 f['geometry'].get('type') in ('LineString', 'MultiLineString')]
		except Exception as e:	# noqa: BLE001
			log('tracks: %s: %s' % (url, e))
			continue
		if not feats:
			log('tracks: %s: %s: none in the region' % (url, info.get('name')))
			continue
		km = sum(line_km(f['geometry']) for f in feats)
		log('tracks: %d lines, %.0f km from %s (%s); fields %s' % (len(feats), km, url, info.get('name'),
		    sorted(feats[0]['properties'])))
		for k in sorted(feats[0]['properties']):
			vals = {}
			for f in feats:
				v = f['properties'].get(k)
				vals[v] = vals.get(v, 0.0) + line_km(f['geometry'])
			if 1 < len(vals) <= 25:
				log('tracks: km by %s: %s' % (k, sorted(((str(v), round(n)) for v, n in vals.items()),
				    key=lambda x: -x[1])))
		with open(os.path.join(out, 'tracks.geojson'), 'w', encoding='utf-8') as f:
			json.dump({'type': 'FeatureCollection', 'features': feats}, f)
		sources.append('tracks.geojson: %s (Department of Conservation, CC BY 4.0), %s' % (info.get('name'), url))
		return
	raise RuntimeError('no layer of tracks answered')


def main():
	if len(sys.argv) != 2:
		print(__doc__)
		sys.exit(2)
	out = sys.argv[1]
	os.makedirs(out, exist_ok=True)
	natural_earth(out)
	try:
		huts(out)
	except Exception as e:	# noqa: BLE001
		log('huts: FAILED: %s' % e)
	try:
		tracks(out)
	except Exception as e:	# noqa: BLE001
		log('tracks: FAILED: %s' % e)
	tiles, mosaic, t = dem(out)
	import time
	deadline = time.monotonic() + FINE_BUDGET_S
	try:
		peaks_and_towns(out, tiles, mosaic, t, deadline)
	except Exception as e:	# noqa: BLE001
		log('names: FAILED: %s' % e)
	try:
		summits(out, tiles, mosaic, t, deadline)
	except Exception as e:	# noqa: BLE001
		log('summits: FAILED: %s' % e)
	with open(os.path.join(out, 'sources.txt'), 'w', encoding='utf-8') as f:
		f.write('\n'.join(sources) + '\n')
	log('sources:\n  ' + '\n  '.join(sources))


if __name__ == '__main__':
	main()
