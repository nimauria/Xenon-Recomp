//! Measures how much of the Xbox 360 Xenon implements.
//!
//! `inventory` lists every operation, `signals` says what the source has for
//! each, `manifest` adds reviewed classifications, `evidence` adds test
//! results, `model` combines them into one state per operation, and `report`
//! and `dashboard` draw the result. `github` and `publish` are the only
//! modules that reach outside the repository.

pub mod changes;
pub mod dashboard;
pub mod evidence;
pub mod github;
pub mod inventory;
pub mod manifest;
pub mod model;
pub mod publish;
pub mod repo;
pub mod report;
pub mod signals;

pub type Result<T> = std::result::Result<T, String>;
