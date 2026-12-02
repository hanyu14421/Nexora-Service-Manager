#ifndef NX_VERSION_H
#define NX_VERSION_H

/* 构建信息查询入口。返回静态字符串，调用方不得释放。 */
const char *nx_version_string(void);
const char *nx_build_type_string(void);

#endif /* NX_VERSION_H */
