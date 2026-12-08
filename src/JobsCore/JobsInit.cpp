#include "JobsInit.hpp"

#include <iostream>

#include "DeletionQueueComponent.hpp"
#include "DeletionQueueContext.hpp"
#include "JobsCore/Managers/JobManager.hpp"
#include "JobsCore/OrhescyonTaskflowAdapter.hpp"

void JobsInit::Run(Orhescyon::GeneralManager& gm, JobRuntime& jobRuntime)
{
#ifdef _DEBUG
	std::cout << "JOBSINIT::RUN::Start init" << std::endl;
#endif //_DEBUG

	initJobs(gm, jobRuntime);

#ifdef _DEBUG
	std::cout << "JOBSINIT::RUN::Succes!" << std::endl;
#endif //_DEBUG
}

void JobsInit::initJobs(Orhescyon::GeneralManager& gm, JobRuntime& jobRuntime)
{
	DeletionQueue* dq = gm.getContextComponent<DeletionQueueContext, DeletionQueueComponent>()->queue;

	JobManager::init(jobRuntime);
	dq->push_function([]() { JobManager::destroy(); });

	OrhescyonTaskflowAdapter* ecsJobs = new OrhescyonTaskflowAdapter();
	gm.setJobSystem(ecsJobs);
	dq->push_function([ecsJobs]() { delete ecsJobs; });
}
