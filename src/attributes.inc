#include "leaf.inc"
/* Shortform attribute fork. A NULL name requests the FreeBSD packed list. */
static int
get_attrs(struct vnode *vp, int flags, const char *name, uint8_t **value,
	  size_t *len, struct uio *list)
{
	uint8_t *p = NODE(vp)->data;
	unsigned off = (VOL(vp)->v4 ? 100 : CORE) + 8U * p[82], limit = VOL(vp)->isize;
	*len = 0;
	if (!p[82] || (VOL(vp)->v4 && p[83] == EXTENTS && !be16dec(p + 80)))
		return name ? ENOATTR : 0;
	if (p[83] == EXTENTS || p[83] == BTREE)
		return VOL(vp)->v4 ? EOPNOTSUPP : leaf_attrs(vp, flags, name, value, len, list);
	if (p[83] != LOCAL)
		return EOPNOTSUPP;
	if (off + 4 > limit)
		return EIO;
	p += off;
	unsigned total = be16dec(p), count = p[2];
	if (total < 4 || total > limit - off)
		return EIO;
	uint8_t *end = p + total;
	p += 4;
	for (unsigned i = 0; i < count; i++) {
		if (end - p < 3)
			return EIO;
		unsigned n = p[0], v = p[1], f = p[2];
		if (!n || end - p < 3 + n + v)
			return EIO;
		if (f == flags) {
			if (!name) {
				*len += 1 + n;
				if (list) {
					int e = uiomove(p, 1, list);
					if (!e)
						e = uiomove(p + 3, n, list);
					if (e)
						return e;
				}
			} else if (strlen(name) == n &&
				   !memcmp(p + 3, name, n)) {
				*value = malloc(MAX(1U, v), M_XRO, M_WAITOK);
				memcpy(*value, p + 3 + n, v);
				*len = v;
				return 0;
			}
		}
		p += 3 + n + v;
	}
	return name ? ENOATTR : 0;
}

/* Linux XFS stores POSIX ACLs as big-endian SGI root attributes. */
static int
decode_acl(struct vnode *vp, acl_type_t type, struct acl *acl)
{
	uint8_t *v;
	size_t len;
	int e = get_attrs(
	    vp, 2, type == ACL_TYPE_ACCESS ? "SGI_ACL_FILE" : "SGI_ACL_DEFAULT",
	    &v, &len, NULL);
	if (e)
		return e;
	uint8_t *allocated = v;
	e = EIO;
	if (len < 4)
		goto out;
	unsigned count = be32dec(v);
	if (count > ACL_MAX_ENTRIES || len != 4 + 12 * count)
		goto out;
	acl->acl_maxcnt = ACL_MAX_ENTRIES;
	acl->acl_cnt = count;
	v += 4;
	for (unsigned i = 0; i < count; i++, v += 12) {
		struct acl_entry *a = &acl->acl_entry[i];
		a->ae_tag = be32dec(v);
		a->ae_id = be32dec(v + 4);
		a->ae_perm = be16dec(v + 8);
	}
	e = acl_posix1e_check(acl) ? EIO : 0;
out:
	free(allocated, M_XRO);
	return e;
}

static int
xgetacl(struct vop_getacl_args *ap)
{
	struct acl *a = ap->a_aclp;
	if (ap->a_type != ACL_TYPE_ACCESS && ap->a_type != ACL_TYPE_DEFAULT)
		return EOPNOTSUPP;
	memset(a, 0, sizeof(*a));
	int e = decode_acl(ap->a_vp, ap->a_type, a);
	if (e != ENOATTR)
		return e;
	a->acl_maxcnt = ACL_MAX_ENTRIES;
	if (ap->a_type == ACL_TYPE_DEFAULT)
		return 0;
	unsigned mode = be16dec(NODE(ap->a_vp)->data + 2);
	const int tags[] = {ACL_USER_OBJ, ACL_GROUP_OBJ, ACL_OTHER};
	a->acl_cnt = 3;
	for (int i = 0; i < 3; i++) {
		a->acl_entry[i].ae_tag = tags[i];
		a->acl_entry[i].ae_id = ACL_UNDEFINED_ID;
		a->acl_entry[i].ae_perm = (mode >> (6 - 3 * i)) & 7;
	}
	return 0;
}

static int
read_user_attrs(struct vnode *vp, int ns, const char *name, struct uio *u,
		size_t *size, struct ucred *cred)
{
	if (ns != EXTATTR_NAMESPACE_USER)
		return EOPNOTSUPP;
	int e = VOP_ACCESS(vp, VREAD, cred, curthread);
	if (e)
		return e;
	uint8_t *value = NULL;
	size_t len;
	e = get_attrs(vp, 0, name, &value, &len, u);
	if (e)
		return e;
	if (size)
		*size = len;
	if (name && u)
		e = uiomove(value, len, u);
	if (value)
		free(value, M_XRO);
	return e;
}
static int
xattr_get(struct vop_getextattr_args *ap)
{
	return read_user_attrs(ap->a_vp, ap->a_attrnamespace, ap->a_name,
			       ap->a_uio, ap->a_size, ap->a_cred);
}
static int
xattr_list(struct vop_listextattr_args *ap)
{
	return read_user_attrs(ap->a_vp, ap->a_attrnamespace, NULL, ap->a_uio,
			       ap->a_size, ap->a_cred);
}
