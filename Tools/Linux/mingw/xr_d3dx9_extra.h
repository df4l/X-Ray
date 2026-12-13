/*
 * The DirectX SDK declares the D3DXPlaneDot* helpers with a D3DXVECTOR3;
 * MinGW-w64 (from Wine) only has them for a D3DXVECTOR4.
 */
#if defined(__cplusplus) && defined(__D3DX9MATH_H__) && !defined(XR_D3DX9_EXTRA_H)
#define XR_D3DX9_EXTRA_H
static inline FLOAT D3DXPlaneDotCoord(const D3DXPLANE *pp, const D3DXVECTOR3 *pv)
{
    return pp->a * pv->x + pp->b * pv->y + pp->c * pv->z + pp->d;
}
static inline FLOAT D3DXPlaneDotNormal(const D3DXPLANE *pp, const D3DXVECTOR3 *pv)
{
    return pp->a * pv->x + pp->b * pv->y + pp->c * pv->z;
}
#endif
