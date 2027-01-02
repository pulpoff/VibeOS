/* the cheapest cut: what the engine needs for the products against what the memory needs, tile by tile */
static double price(const struct cv *c, int tw, int th, int ops, u32 *in, u32 *out)
{
	const int cw = up(tw + c->k - 1, 4) / 4, ch = up(th + c->k - 1, 4) / 4; const u32 i = (u32)up(c->C / 4 * cw * ch * 16, 256), o = (u32)up(ops * 4 * 2 * tw * th, 256), w = (u32)up(ops * 16 * c->S1, 256);
	*in = i; *out = o; if (i + (c->pout[0] ? 4 : 1) * MASK + 2 * (o + w) > TOP) return 1e30;
	const double nz = c->nz > 0 ? c->nz + .5 : 9.3, cell = c->k == 1 ? 7.86 + 1.28 * (tw * th / 256.0 > 1 ? (tw * th / 16) - 1 : 0) : nz * (tw * th / 16), work = (c->C / 4.0 * cell + 300) / 933e6 * ops, mem = 4.0 * (o + w) / 8.2e9 + 1e-6;
	const int tiles = up(c->W, tw) / tw * (up(c->H, th) / th), blocks = up(c->N / 16, ops) / ops; return tiles * (4.0 * i / 8.2e9 + 2e-6 + blocks * (work > mem ? work + .5e-6 : mem + .5e-6));
}
int cv_plan(struct cv *c)
{
	double low = 1e29; u32 i, o;
	if (c->C % 4 || c->N % 16 || c->S1 % 16) return -1;
	for (int tw = c->W; tw >= 8; tw = tw / 2) { if (c->W % tw || tw % 4) break; for (int th = c->H; th >= 4; th -= 4) { if (c->H % th) continue; for (int ops = 1; ops <= 16; ops++) { if (c->N / 16 % ops || (c->pout[0] && c->N / 64 % ops)) continue; const double p = price(c, tw, th, ops, &i, &o); if (p < low) { low = p; c->tw = tw; c->th = th; c->ops = ops; } } } }
	if (low > 1e28) return -1;
	c->best = low; price(c, c->tw, c->th, c->ops, &i, &o); c->cw = up(c->tw + c->k - 1, 4) / 4; c->ch = up(c->th + c->k - 1, 4) / 4; c->ntx = c->W / c->tw; c->nty = c->H / c->th; c->tin = 4 * i; c->tout = (u32)(c->N * 2 * c->tw * c->th);
	if (o != (u32)(c->ops * 8 * c->tw * c->th)) return -1;	/* (small tiles: several operations a block make it a multiple of 256) */
	return 0;
}
