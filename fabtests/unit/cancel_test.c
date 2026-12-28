/*
 * Copyright (c) 2026 Dezhen Lu.  All rights reserved.
 *
 * This software is available to you under a choice of one of two
 * licenses.  You may choose to be licensed under the terms of the GNU
 * General Public License (GPL) Version 2, available from the file
 * COPYING in the main directory of this source tree, or the
 * BSD license below:
 *
 *     Redistribution and use in source and binary forms, with or
 *     without modification, are permitted provided that the following
 *     conditions are met:
 *
 *      - Redistributions of source code must retain the above
 *        copyright notice, this list of conditions and the following
 *        disclaimer.
 *
 *      - Redistributions in binary form must reproduce the above
 *        copyright notice, this list of conditions and the following
 *        disclaimer in the documentation and/or other materials
 *        provided with the distribution.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
 * NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS
 * BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN
 * ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
 * CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <rdma/fi_cm.h>
#include <rdma/fi_domain.h>
#include <rdma/fi_endpoint.h>
#include <rdma/fi_errno.h>
#include <rdma/fi_tagged.h>

#include "shared.h"
#include "unit_common.h"

#define CANCEL_TIMEOUT_MS	5000
#define CANCEL_TAG		0xC

static char err_buf[512];
static fi_addr_t self_addr;
static char rx_data[64];

static int open_endpoint(void)
{
	struct fi_cq_attr attr = { .format = FI_CQ_FORMAT_CONTEXT };
	struct fi_av_attr attr_av = { .type = FI_AV_UNSPEC };
	char name[FT_MAX_CTRL_MSG];
	size_t namelen = sizeof(name);
	int ret;

	ret = fi_domain(fabric, fi, &domain, NULL);
	if (ret)
		return ret;
	ret = fi_av_open(domain, &attr_av, &av, NULL);
	if (ret)
		return ret;
	ret = fi_cq_open(domain, &attr, &rxcq, NULL);
	if (ret)
		return ret;
	ret = fi_endpoint(domain, fi, &ep, NULL);
	if (ret)
		return ret;
	ret = fi_ep_bind(ep, &av->fid, 0);
	if (ret)
		return ret;
	ret = fi_ep_bind(ep, &rxcq->fid, FI_SEND | FI_RECV);
	if (ret)
		return ret;
	if (fi->domain_attr->mr_mode & FI_MR_LOCAL) {
		ret = fi_mr_reg(domain, rx_data, sizeof(rx_data), FI_RECV, 0,
				0, 0, &mr, NULL);
		if (ret)
			return ret;
		if (fi->domain_attr->mr_mode & FI_MR_ENDPOINT) {
			ret = fi_mr_bind(mr, &ep->fid, 0);
			if (ret)
				return ret;
		}
	}
	ret = fi_enable(ep);
	if (ret)
		return ret;
	if (fi->domain_attr->mr_mode & FI_MR_LOCAL &&
	    fi->domain_attr->mr_mode & FI_MR_ENDPOINT) {
		ret = fi_mr_enable(mr);
		if (ret)
			return ret;
	}

	ret = fi_getname(&ep->fid, name, &namelen);
	if (ret)
		return ret;
	ret = fi_av_insert(av, name, 1, &self_addr, 0, NULL);
	return ret == 1 ? 0 : ret < 0 ? ret : -FI_EOTHER;
}

static void close_endpoint(void)
{
	FT_CLOSE_FID(ep);
	FT_CLOSE_FID(mr);
	FT_CLOSE_FID(rxcq);
	FT_CLOSE_FID(av);
	FT_CLOSE_FID(domain);
}

static int post_recv(bool tagged, fi_addr_t src, struct fi_context2 *ctx)
{
	void *desc = mr ? fi_mr_desc(mr) : NULL;

	return (int) (tagged ?
		fi_trecv(ep, rx_data, sizeof(rx_data), desc, src, CANCEL_TAG, 0,
			 ctx) :
		fi_recv(ep, rx_data, sizeof(rx_data), desc, src, ctx));
}

static int cancel_recv(struct fi_context2 *ctx)
{
	struct fi_cq_err_entry err = { 0 };
	struct fi_cq_entry comp;
	uint64_t start;
	int ret;

	ret = (int) fi_cancel(&ep->fid, ctx);
	if (ret) {
		FT_UNIT_STRERR(err_buf, "fi_cancel failed", ret);
		return ret;
	}

	start = ft_gettime_ms();
	do {
		ret = (int) fi_cq_read(rxcq, &comp, 1);
	} while (ret == -FI_EAGAIN &&
		 ft_gettime_ms() - start < CANCEL_TIMEOUT_MS);
	if (ret != -FI_EAVAIL) {
		sprintf(err_buf, "no error completion: fi_cq_read returned %d",
			ret);
		return -FI_EOTHER;
	}

	ret = (int) fi_cq_readerr(rxcq, &err, 0);
	if (ret != 1) {
		sprintf(err_buf, "fi_cq_readerr returned %d", ret);
		return -FI_EOTHER;
	}
	if (err.err != FI_ECANCELED || err.op_context != ctx) {
		sprintf(err_buf, "wrong error entry: err %d, context %p not %p",
			err.err, err.op_context, (void *) ctx);
		return -FI_EOTHER;
	}
	return 0;
}

/* Post two receives and cancel them, the later one first. */
static int cancel_two(bool tagged, bool directed)
{
	struct fi_context2 ctx[2];
	fi_addr_t src;
	int i, ret;

	ret = open_endpoint();
	if (ret) {
		FT_UNIT_STRERR(err_buf, "opening the endpoint failed", ret);
		goto out;
	}

	src = directed ? self_addr : FI_ADDR_UNSPEC;
	for (i = 0; i < 2; i++) {
		ret = post_recv(tagged, src, &ctx[i]);
		if (ret) {
			FT_UNIT_STRERR(err_buf, "posting a receive failed",
				       ret);
			goto out;
		}
	}
	for (i = 1; !ret && i >= 0; i--)
		ret = cancel_recv(&ctx[i]);
out:
	close_endpoint();
	return TEST_RET_VAL(ret, ret ? FAIL : PASS);
}

static int cancel_msg(void)
{
	return cancel_two(false, false);
}

static int cancel_msg_directed(void)
{
	return cancel_two(false, true);
}

static int cancel_tagged(void)
{
	return cancel_two(true, false);
}

static int cancel_tagged_directed(void)
{
	return cancel_two(true, true);
}

static struct test_entry test_array[] = {
	TEST_ENTRY(cancel_msg, "Test canceling a receive from any source"),
	TEST_ENTRY(cancel_msg_directed,
		   "Test canceling a receive from one source"),
	TEST_ENTRY(cancel_tagged,
		   "Test canceling a tagged receive from any source"),
	TEST_ENTRY(cancel_tagged_directed,
		   "Test canceling a tagged receive from one source"),
	{ NULL, "" }
};

static void usage(char *name)
{
	ft_unit_usage(name, "Unit test for canceling receives");
}

int main(int argc, char **argv)
{
	int op, ret, cleanup_ret;
	int failed = 0;

	hints = fi_allocinfo();
	if (!hints)
		return EXIT_FAILURE;

	while ((op = getopt(argc, argv, FAB_OPTS "h")) != -1) {
		switch (op) {
		default:
			ft_parseinfo(op, optarg, hints, &opts);
			break;
		case '?':
		case 'h':
			usage(argv[0]);
			return EXIT_FAILURE;
		}
	}

	hints->ep_attr->type = FI_EP_RDM;
	hints->caps = FI_MSG | FI_TAGGED | FI_DIRECTED_RECV;
	hints->mode = FI_CONTEXT | FI_CONTEXT2;
	hints->domain_attr->mr_mode = opts.mr_mode;

	ret = fi_getinfo(FT_FIVERSION, NULL, 0, 0, hints, &fi);
	if (ret) {
		FT_PRINTERR("fi_getinfo", ret);
		goto out;
	}

	ret = fi_fabric(fi->fabric_attr, &fabric, NULL);
	if (ret) {
		FT_PRINTERR("fi_fabric", ret);
		goto out;
	}

	printf("Testing fi_cancel on fabric %s\n", fi->fabric_attr->name);

	failed = run_tests(test_array, err_buf);
	if (failed > 0)
		printf("Summary: %d tests failed\n", failed);
	else
		printf("Summary: all tests passed\n");

out:
	cleanup_ret = ft_free_res();
	return ret ? ft_exit_code(ret) :
		cleanup_ret ? ft_exit_code(cleanup_ret) :
			(failed > 0) ? EXIT_FAILURE : EXIT_SUCCESS;
}
